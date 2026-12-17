# RGB 灯效 — 按键控制说明

已放弃 DYA Studio 魔改前端，改为纯按键控制（`CONFIG_ZMK_RGB_EFFECTS_DYA_STUDIO_RPC=n`）。
32 种灯效 + VCC 供电开关 + 灯效开关，全部通过 `&rgb_fx` behavior 操作。

## 当前按键映射（SYMBOL 层，即 `&lt 2 xxx`）

| 位置 | 命令 | 作用 |
|---|---|---|
| Q 位 | `&rgb_fx RGB_FX_TOG` | 灯效开/关（软件） |
| W 位 | `&rgb_fx RGB_FX_VCT` | VCC 供电开/关（硬件 P0.30） |
| E 位 | `&rgb_fx RGB_FX_EFF` | 下一种灯效 |
| R 位 | `&rgb_fx RGB_FX_EFR` | 上一种灯效 |
| A 位 | `&rgb_fx RGB_FX_BRI` | 亮度 +5 |
| S 位 | `&rgb_fx RGB_FX_BRD` | 亮度 -5 |
| D 位 | `&rgb_fx RGB_FX_SPI` | 速度 +1 |
| F 位 | `&rgb_fx RGB_FX_SPD` | 速度 -1 |
| Z 位 | `&rgb_fx RGB_FX_HUI` | 色相 +10 |
| X 位 | `&rgb_fx RGB_FX_HUD` | 色相 -10 |
| C 位 | `&rgb_fx RGB_FX_SAI` | 饱和度 +10 |
| V 位 | `&rgb_fx RGB_FX_SAD` | 饱和度 -10 |
| 左下拇指 | `&rgb_fx RGB_FX_VCO` | VCC 强制开 |
| 左下拇指 2 | `&rgb_fx RGB_FX_VCF` | VCC 强制关 |

> 进入 SYMBOL 层：默认层左上角 `&lt 2 TAB`（轻按 TAB）。

## 两个开关的区别

- **灯效开关 (`TOG`)**：软件层面启停动画，灯珠全灭但 VCC 保持供电。
- **VCC 开关 (`VCT`)**：硬件层面切断/接通灯带供电（P0.30 高=通电），彻底省电。
  只有「灯效开」且「VCC 开」时灯才会亮。

## 36 种灯效编号

```
0  Solid        1  Breathe      2  Comet        3  Ripple
4  Gradient     5  Zipper       6  Twinkle      7  Heartbeat
8  Rainbow Wave 9  Rainbow Cycle 10 Meteor      11 Meteor Shower
12 Breathing Rainbow 13 Wave    14 Knight       15 Cylon
16 Strobe       17 Lightning    18 Fire         19 Ice
20 Aurora       21 Plasma       22 Sparkle      23 Random Hue
24 Lava         25 Ocean        26 Pinwheel     27 Digital Rain
28 Christmas    29 Color Wipe   30 Rainbow Spiral 31 Disco
32 Split        33 Zigzag       34 Chain        35 Firefly
```

按住 `EFF` 连按可依次循环全部 36 种。

被替换掉的 6 个（与别的效果实质重复）：`Spectrum`（= Rainbow Cycle）、
`Swirl`（= Rainbow Wave）、`Chase`（≈ Knight）、`Candle`（≈ Fire）、
`Hyper Strobe`（= Strobe 只差频率）、`Scanner`（≈ Knight）。它们的编号原样
被上面的新效果占用，所以 DYA 里"第几个效果"不会整体错位。

## 分体同步

按键 behavior 只在 central（右手）执行，改完状态后通过一个轻量 relay event
（`rgb_fx_sync`）把完整状态广播给 peripheral（左手），左右灯效保持一致。
不依赖 Studio RPC，避免之前的通道阻塞 / watchdog 重启问题。

## 持久化

所有参数存在 `zmk-feature-custom-settings` 里（subsystem `rgb_effects`），
重启后保持。每次按键只写变化的字段（1 次 nvs_write），不会阻塞工作队列。

## 同一层上的复位键（`&factory_reset`）

SYMBOL 层第一行的第 2 个键（左右手各一个，位置 1 和 10）：

```
&factory_reset   →   擦除整个 settings 分区并重启，等同于刷一次复位固件
```

- 擦掉的内容：BLE 配对信息、左右手配对地址、层/RGB 等全部 settings。
- 分体处理：按下后 central 先通过 relay event 通知 peripheral，**两只手都会擦除**，
  1 秒后各自重启，所以左右手配对关系是同时清掉的。
- 用途：换电脑、左右手配对错乱、刷了别人的固件之后，按一下就能回到"未配对"状态，
  不用再刷 `reset_charybdis_nano_*.uf2`。
- 注意：这是不可撤销的操作，会丢掉所有自定义设置，所以放在需要按住 `&lt 2` 进入的
  SYMBOL 层，避免误触。

