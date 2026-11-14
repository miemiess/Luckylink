# Luckylink

创新设计课设。

当前版本为基于 DNESP32S3（ESP32-S3）开发板的 Demo 程序版本，存放于 `Demo/`。

## 当前功能

- NimBLE BLE GATT 服务与广播、连接管理。
- LED 控制及闪烁演示。
- 模拟心率数据读取和指示上报。

## 目录

- `Demo/main/`：开发板 Demo 源码。
- `Demo/Docs/`：开发板参考资料与 JTAG 配置说明。
- `Demo/README.md`：原始 NimBLE 示例说明。
- `Demo/sdkconfig`：当前 ESP32-S3 Demo 配置快照。

## 编译与烧录

依赖锁文件记录的 ESP-IDF 版本为 5.5.6，目标为 ESP32-S3。在已配置 ESP-IDF 的终端中执行：

```sh
cd Demo
idf.py build
idf.py -p COM端口 flash monitor
```

当前版本使用模拟心率数据，属于开发板功能验证阶段。
构建目录和组件管理器自动下载的依赖不纳入版本控制。
