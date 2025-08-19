# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## 项目概述

这是一个QEMU插件集合，用于程序执行的性能分析和统计。插件使用QEMU的插件API来插桩翻译块(TB)和指令，收集各种运行时统计信息。

## 构建系统

项目同时支持Meson和Make构建系统：

### Meson构建（推荐）
```bash
# 构建所有插件
meson setup build && meson compile -C build

# 运行测试
meson compile -C build && cd build && meson run
```

### Make构建
```bash
# 构建所有插件
make

# 构建特定插件
make lib<name>.so

# 清理构建产物
make clean

# 运行测试
make run
```

## 插件架构

每个插件都是一个共享库(.so)，实现QEMU插件接口：

- **入口点**: `qemu_plugin_install()` - 初始化插件并注册回调
- **翻译回调**: `vcpu_tb_trans()` - 翻译基本块时调用
- **执行回调**: 各种 `vcpu_*_exec()` 函数用于运行时插桩
- **退出回调**: `plugin_exit()` - 清理和输出结果

### 可用插件

1. **bb.c** - 基本块和指令计数，支持每CPU统计
2. **insn.c** - 指令计数，支持模式匹配和寄存器访问
3. **mem.c** - 内存访问跟踪（读/写，I/O vs 内存）
4. **tbstat.c** - 翻译块统计和热点分析
5. **syscall.c** - 系统调用跟踪
6. **inline.c** - 内联插桩示例
7. **empty.c** - 最小插件，用于测量插桩开销

## 插件使用

使用QEMU的`-plugin`选项加载插件：

```bash
# 基本用法
qemu-riscv64 -plugin ./libinsn.so <程序>

# 带插件参数
qemu-riscv64 -plugin ./libinsn.so,match=ecall -d plugin <程序>

# 内存跟踪，启用I/O检测
qemu-riscv64 -plugin ./libmem.so,haddr=true,inline=true <程序>
```

## 开发说明

- 所有插件需要QEMU头文件，位置：`/nfs/home/yanyue/tools/qemu/include/qemu`
- 插件使用GLib作为数据结构和工具库
- `tbstat.c`插件会输出详细分析到`top_blocks_with_instructions.txt`文件
- 测试程序位置：`/nfs/home/yanyue/tests/riscv_tests/hello`

## 常用插件参数

- `inline=true/false` - 使用内联vs回调插桩
- `match=<模式>` - 匹配特定指令模式（insn插件）
- `haddr=true/false` - 启用硬件地址跟踪（mem插件）
- `sizes=true/false` - 跟踪指令大小统计
- `idle=true/false` - 报告CPU空闲状态