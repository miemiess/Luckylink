# LuckyLink 挂坠固件（ESP-IDF v5.5.6，NimBLE）

- 功能规范：`Docs/LuckyLink开发规范-v0.2.md`；APP 接口：`Docs/LuckyLink_App_Interface_Guide.md`。
- 支持两块硬件：开发板（默认）和产品 PCB，由 Kconfig `LUCKYLINK_BOARD` 选择。
  **换板、产品板编译烧录、新板实测：先读 `Docs/换板指南.md` 并按它执行。**
- 引脚和板级参数只在 `components/board/include/board_config_<板>.h`，两板共用参数在 `board_config.h`；业务模块不得硬编码引脚。
- 用户用中文沟通；只在用户要求时提交 / 推送；不要结束用户的串口监视器等进程（请用户关闭）。
