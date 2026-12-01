# LuckyLink 挂坠固件（ESP-IDF v5.5.6，NimBLE）

- 功能规范：`Docs/LuckyLink开发规范-v0.2.md`；APP 接口：`Docs/LuckyLink_App_Interface_Guide.md`。
- 只支持 LuckyLink 产品 PCB（开发板支持已于 2026-11-27 移除）。硬件说明见 `Docs/Final_Schematic.md`。
  **编译烧录、新板实测：先读 `Docs/产品板指南.md` 并按它执行。** 纯硬件测试用独立工程 `E:\workfloder\Lucky_link\PCB_test`。
- 分层：`components/` 只放 BSP（`bsp_*`，底层驱动 + 通用函数，引脚由调用者传入，不含业务）；`main/` 是业务层，只经 `bsp_board.h` 访问硬件。
- 引脚和板级参数只在 `components/bsp_board/include/bsp_board_config.h`；与硬件无关的交互参数和 FreeRTOS 任务表（优先级、栈）在 `main/app_config.h`；业务模块不得硬编码引脚。
- 监视器用 `idf.py -p COMx monitor --no-reset`（不加会复位芯片）。
- 用户用中文沟通；只在用户要求时提交 / 推送；不要结束用户的串口监视器等进程（请用户关闭）。
