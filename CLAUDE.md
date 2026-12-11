# LuckyLink 挂坠固件（ESP-IDF v5.5.6，NimBLE）

- 功能规范：`Docs/LuckyLink开发规范-v0.2.md`；APP 接口：`Docs/LuckyLink_App_Interface_Guide.md`。
- 目标硬件只有 LuckyLink 产品 PCB（不再使用任何开发板，不要添加开发板适配）。硬件说明见 `Docs/Final_Schematic.md`。
  **编译烧录、新板实测：先读 `Docs/产品板指南.md` 并按它执行。** 纯硬件测试用独立工程 `E:\workfloder\Lucky_link\PCB_test`。
- 分层：驱动来自私有库 ESP32S3_Luca_BSP（`E:\workfloder\ESP32S3_Luca_BSP`，按 `components/bsp_board/idf_component.yml` 锁定版本，规范见该库的 `.claude/skills/esp32s3-bsp/SKILL.md`）；`components/` 有 `bsp_board`（引脚表 + 装配）和 `bsp_ota`（OTA 分区保护与刷写）；`main/` 是业务层，只经 `bsp_board.h` / `bsp_board()` 访问硬件。驱动的问题改在库里、发新版本，不要在本工程复制驱动代码。
- 引脚和板级参数只在 `components/bsp_board/include/bsp_board_config.h`；与硬件无关的交互参数和 FreeRTOS 任务表（优先级、栈）在 `main/app_config.h`；业务模块不得硬编码引脚。
- 监视器用 `idf.py -p COMx monitor --no-reset`（不加会复位芯片）。
- VS Code 报 `#include` 错误但能编译时，运行 `idf.py reconfigure` 刷新 `build/compile_commands.json`；增删组件或文件、改依赖、切换分支后都要刷新。
- 用户用中文沟通；只在用户要求时提交 / 推送；不要结束用户的串口监视器等进程（请用户关闭）。
