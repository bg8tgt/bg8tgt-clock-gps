#pragma once
// ============================================================================
// radio_sink.h — 音频输出抽象 + 通用 I2S 实现
// ----------------------------------------------------------------------------
// web_radio 只依赖 4 个方法，所以任何音频输出（ES8311 / MAX98357A / PCM5102
// / 内部 DAC / ai_vox 设备）都能挂上来，不需要改 web_radio.h 一行。
//
// 用法 A（本文件自带的通用 I2S 输出，适合 MAX98357A / PCM5102 等 I2S DAC）：
//     static radio_sink::I2sSink sink;      // 全局或 static，生命周期要够长
//     web_radio::Init(&sink);
//
// 用法 B（你已有音频设备对象，只要它有 OpenOutput/CloseOutput/Write/output_sample_rate）：
//     static radio_sink::ObjectSink<MyDevice> sink(&my_device);
//     web_radio::Init(&sink);
//
// ★ 为什么 Write 的粒度这么重要（卡顿第一元凶）：
//   I2S 是「DMA 从缓冲取数 → 送移位寄存器」的硬实时通路。DMA 描述符播完
//   如果软件没补上新数据，硬件要么重复最后一帧（爆音），要么填 0（静音缺口）。
//   所以每次写入必须 ≥ 一个描述符的时长，否则 DMA 长期半空 = 持续咔哒。
//   web_radio 已按 OutChunk()（= 一个描述符）累积，这里不再二次切碎。
// ============================================================================

#include <Arduino.h>
#include <driver/i2s_std.h>
#include <esp_err.h>

#include "radio_config.h"

namespace radio_sink {

// ============================================================================
// 抽象接口：web_radio 只认这 4 个方法
// ============================================================================
class RadioSink {
 public:
  virtual ~RadioSink() = default;
  virtual bool     OpenOutput(uint32_t sample_rate) = 0;
  virtual void     CloseOutput() = 0;
  virtual size_t   Write(const int16_t* pcm, size_t samples) = 0;  // samples = 采样点数，非字节
  virtual uint32_t output_sample_rate() = 0;
};

// ============================================================================
// 适配器：把任意「有同名方法」的设备包成 RadioSink
//   典型：ai_vox::AudioDeviceEs8311、你自己的 Codec 类
// ============================================================================
template <class Dev>
class ObjectSink : public RadioSink {
 public:
  explicit ObjectSink(Dev* dev) : dev_(dev) {}
  bool OpenOutput(uint32_t rate) override { return dev_->OpenOutput(rate); }
  void CloseOutput() override { dev_->CloseOutput(); }
  size_t Write(const int16_t* pcm, size_t samples) override { return dev_->Write(pcm, samples); }
  uint32_t output_sample_rate() override { return dev_->output_sample_rate(); }

 private:
  Dev* dev_;
};

// ============================================================================
// 通用 I2S 输出（ESP-IDF v5 统一 i2s_std 驱动，ESP32 全系可用）
// ----------------------------------------------------------------------------
// ★ 为什么固定输出 STEREO 而不是 MONO：
//   经典 ESP32 的 I2S 对单声道 slot 支持不完整（部分型号只出左声道、
//   部分直接静音）。把 mono 采样复制到 L/R 两个 slot 是跨 ESP32 全系
//   （ESP32 / S2 / S3 / C3 / C6）最稳的写法，代价只有 2 倍 I2S 带宽，
//   16 kHz 下 = 64 KB/s，忽略不计。
// ============================================================================
class I2sSink : public RadioSink {
 public:
  I2sSink() = default;
  ~I2sSink() override { CloseOutput(); }

  bool OpenOutput(uint32_t sample_rate) override {
    if (tx_) CloseOutput();

    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    // 4 个描述符 × 30 ms = 120 ms 硬件缓冲：软件偶尔被 WiFi/UI 抢占时靠它续命。
    // 低于 60 ms 在通用 ESP32 上（WiFi 抢占更凶）必现卡顿。
    chan_cfg.dma_desc_num  = 4;
    chan_cfg.dma_frame_num = radio_cfg::DmaFrameNum();
    chan_cfg.auto_clear    = true;   // 欠载时填 0（静音）而不是重复旧帧（爆音）

    esp_err_t err = i2s_new_channel(&chan_cfg, &tx_, nullptr);
    if (err != ESP_OK) {
      printf("[I2S] new_channel failed: %s\n", esp_err_to_name(err));
      tx_ = nullptr;
      return false;
    }

    i2s_std_config_t std_cfg = {
        .clk_cfg  = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg =
            {
                .mclk = (RADIO_I2S_MCLK >= 0) ? (gpio_num_t)RADIO_I2S_MCLK : I2S_GPIO_UNUSED,
                .bclk = (gpio_num_t)RADIO_I2S_BCLK,
                .ws   = (gpio_num_t)RADIO_I2S_WS,
                .dout = (gpio_num_t)RADIO_I2S_DOUT,
                .din  = I2S_GPIO_UNUSED,
                .invert_flags = {.mclk_inv = false, .bclk_inv = false, .ws_inv = false},
            },
    };

    err = i2s_channel_init_std_mode(tx_, &std_cfg);
    if (err != ESP_OK) {
      printf("[I2S] init_std_mode failed: %s\n", esp_err_to_name(err));
      i2s_del_channel(tx_);
      tx_ = nullptr;
      return false;
    }

    err = i2s_channel_enable(tx_);
    if (err != ESP_OK) {
      printf("[I2S] enable failed: %s\n", esp_err_to_name(err));
      i2s_del_channel(tx_);
      tx_ = nullptr;
      return false;
    }

    rate_ = sample_rate;
    cap_  = (size_t)radio_cfg::OutChunk();
    // 立体声暂存：cap_ 帧 × 2 声道。放内部 RAM（DMA 邻近，不能是 PSRAM）
    if (!st_) st_ = (int16_t*)heap_caps_malloc(cap_ * 2 * sizeof(int16_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!st_) {
      printf("[I2S] stereo buffer alloc failed (%u B)\n", (unsigned)(cap_ * 4));
      CloseOutput();
      return false;
    }
    printf("[I2S] open ok: %u Hz stereo, desc=%d x %d frames (%d ms total)\n",
           (unsigned)sample_rate, 4, radio_cfg::DmaFrameNum(), 4 * 1000 * radio_cfg::DmaFrameNum() / (int)sample_rate);
    return true;
  }

  void CloseOutput() override {
    if (tx_) {
      i2s_channel_disable(tx_);
      i2s_del_channel(tx_);
      tx_ = nullptr;
    }
    if (st_) {
      heap_caps_free(st_);
      st_ = nullptr;
    }
    rate_ = 0;
  }

  size_t Write(const int16_t* pcm, size_t samples) override {
    if (!tx_ || !st_) return 0;
    size_t done = 0;
    while (done < samples) {
      size_t n = samples - done;
      if (n > cap_) n = cap_;
      for (size_t i = 0; i < n; ++i) {
        st_[2 * i]     = pcm[done + i];
        st_[2 * i + 1] = pcm[done + i];
      }
      size_t    written = 0;
      const size_t bytes = n * 2 * sizeof(int16_t);
      esp_err_t err = i2s_channel_write(tx_, st_, bytes, &written, pdMS_TO_TICKS(1000));
      if (err != ESP_OK) {
        // 超时通常是下游没在消费（DMA 未启动）；不打印到死，节流交给上层
        return done;
      }
      done += (written / (2 * sizeof(int16_t)));
      if (written < bytes) break;   // 写一半就超时，别死等
    }
    return done;
  }

  uint32_t output_sample_rate() override { return rate_; }

 private:
  i2s_chan_handle_t tx_  = nullptr;
  int16_t*          st_  = nullptr;
  size_t            cap_ = 0;
  uint32_t          rate_ = 0;
};

}  // namespace radio_sink
