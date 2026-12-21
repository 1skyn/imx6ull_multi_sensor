# i.MX6ULL 多传感器采集与 LCD 预览

用一个 Linux C 应用同时读取 OV5640 和 AP3216C。每帧按单调时钟关联一条传感器记录，LCD 显示图像、ALS、PS、IR、两路时间戳和时间差。程序直接使用现有设备节点，无需修改驱动或设备树。

![800×480 LCD 离屏效果，输入为测试色条和示例数据](docs/lcd-preview.png)

上图由工程的 `fb_draw()` 在模拟显存中绘制，使用测试色条和示例数据。实际分辨率、帧率、颜色和时差请在板上确认。

## 从编译到第一次预览

在 Ubuntu 的工程目录执行以下命令。

```sh
make
```

[Makefile](Makefile) 顶部的 `TOOLCHAIN_DIR` 填编译器所在的 **bin 目录**。已配置 PATH 时留空即可，默认命令为 `arm-linux-gnueabihf-gcc`。指定目录的写法见下方，示例路径请换成本机实际路径。

```sh
make TOOLCHAIN_DIR=/opt/toolchain/bin OUTPUT_DIR=out
```

默认生成 `./multi_sensor`，指定上述输出目录时生成 `out/multi_sensor`。`21_iic/Makefile` 中的 `KERNELDIR` 供内核模块构建使用，这里不需要它。切换编译器前用原配置执行 `make clean`。应用运行时只需目标系统的常规 C、pthread 和实时库，无需 Qt、OpenCV、字体文件或 JPEG 库。

把可执行文件放到板上。手动加载 AP3216C 驱动后，从串口或 SSH 终端执行下列命令，让应用独占摄像头和 LCD。先退出原摄像头例程、`ap3216cApp` 和其他刷新屏幕的应用。

```sh
ls -l /dev/video0 /dev/ap3216c /dev/fb0
chmod +x ./multi_sensor
./multi_sensor --mode preview
```

靠近或遮挡 AP3216C，观察底部数字和时间戳，按 Ctrl+C 退出。开始时出现短暂的 `N/A` 属于正常现象。随后尝试在可写目录做 10 秒记录。

```sh
./multi_sensor --mode record --duration 10 --output ./data
```

终端的 `Output` 行给出当次会话目录。打开 `frames.csv`，按 `image` 列找到 BMP，按 `sample_id` 在 `sensor.csv` 查找原始样本。`statistics.txt` 保存退出统计。

## 采集模式

| 模式 | LCD 默认开启 | CSV | BMP |
| --- | --- | --- | --- |
| `--mode preview` | 实时预览 | 无 | 无 |
| `--mode record`（默认） | 实时预览 | 每个有效帧和每次成功采样 | 默认约每秒一张 |
| `--mode full` | 实时预览 | 同上 | 尝试每个有效帧都保存 |

`full` 有可能超过 SD 卡带宽。程序优先继续采集，图像槽或记录队列满时统计丢弃量。保存的是未叠加状态栏、未缩放的相机画面，格式为 16 位 RGB565 BMP。

| 参数 | 默认值 | 作用 |
| --- | --- | --- |
| `--camera`、`--sensor`、`--fb` | `/dev/video0`、`/dev/ap3216c`、`/dev/fb0` | 指定设备节点 |
| `--no-lcd` | 关闭此选项 | 跳过 LCD 初始化，可单独测试采集和写盘 |
| `--size 640x480` | LCD 可见分辨率，无屏时 640×480 | 向摄像头请求的尺寸，实际值看启动日志 |
| `--fps 30` | 30 | 可请求 15 或 30，实际值取决于驱动及处理速度 |
| `--interval 125` | 125 ms | AP3216C 读取周期，允许 113 到 60000 ms |
| `--image-interval 1000` | 1000 ms | 定时抓图间隔，设为 0 只记录 CSV，限 record 模式 |
| `--duration 10` | 0 | 运行秒数，0 持续至 Ctrl+C 或 SIGTERM |
| `--output ./data` | `./data` | 自动创建输出目录和独立会话子目录 |

## 建议阅读顺序

1. 读 [src/main.c](src/main.c) 的 `main → capture → sensor_thread / camera_thread`，看设备初始化、线程启动和退出。
2. 读 [摄像头](src/camera.c)、[AP3216C](src/ap3216c.c) 和 [LCD](src/framebuffer.c) 的调用。
3. 读 [时间戳匹配](src/sync.c) 和 [环形缓存](src/ring_buffer.c)，然后看 [异步写盘](src/storage.c)。
4. 在有 GCC、GNU Make 和 Python 3 的 Linux 主机执行 `make test`。这组测试无需连接开发板，模拟设备只链接进测试程序。

更多细节见 [整体架构](docs/01_项目整体架构.md)、[多线程设计](docs/02_多线程设计.md)、[时间戳与数据格式](docs/03_时间戳关联原理.md)、[上板与稳定性测试](docs/04_开发板运行与测试.md)。
