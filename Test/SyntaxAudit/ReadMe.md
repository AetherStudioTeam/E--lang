本文引用的原始结果、生成源码副本、汇编、IR 快照和日志均在本地归档，不随 PR 提交。

Re.KrtC 的语法审计、语义诊断与代码生成回归。

在能执行目标 Linux ELF 的环境中，从仓库根目录运行。可用 `KRTC` 指定编译器路径。

```sh
bash Test/SyntaxAudit/run.sh
python3 Test/SyntaxAudit/test_language_regressions.py
```

`run.sh` 覆盖 **78 个用例**，可传入文件名模式筛选，如 `bash Test/SyntaxAudit/run.sh 'C7*.krt'`。脚本在临时目录编译和运行，检查完整输出或指定退出码。未匹配到可执行用例时返回非零且保留已有报告。

[test_language_regressions.py](test_language_regressions.py) 包含 **47 个测试方法**。正例运行生成的程序，反例检查具体诊断并确认没有生成可执行文件。

| 特性 | 回归范围 |
|---|---|
| 空值和类型 | `??` 的短路求值、`?.` 的接收者只求值一次、零值、类型不兼容、装箱、拆箱和运行时类型检查 |
| 类和函数 | 基类前向引用、继承字段布局、成员可见性、虚方法分派、空接收者、重载歧义、闭包捕获和作用域遮蔽 |
| 写入检查 | 内置 Length 属性和常量不能通过自增、自减或取可写地址修改，常量不能传给 ref 参数，普通同名字段仍可写 |
| 调用和构建 | 宽整数与混合参数、栈存储、同名源文件独立编译、并行构建、可执行权限、输出文件名长度边界、多文件导入、临时对象清理及 `--keep-temp` |
| 枚举 | 自动递增、显式负数、位运算常量、既有成员引用、int32 边界、传参与 switch；重复成员、溢出、除零、未知成员、修改常量均拒绝 |
| 泛型类 | 类型替换、多个类型参数、独立实例、嵌套实例、宽整数与浮点字段、构造函数、类型推断、参数与返回类型、300 字段对象布局；参数数量、未知类型和实例类型不符均拒绝 |
| 命名空间块 | 完整限定路径、点分与嵌套声明、重复打开、内部非限定调用、两个空间中的同名类、实例方法、前向类型引用 |
| ref | 显式与省略调用修饰符、共享别名、作用域遮蔽、转发、递归、全局变量、数组与单次索引求值、窄/宽整数、浮点、指针与可空槽、回调、实例及静态方法、超过六个参数 |
| 跨文件 | 三个文件的引用传递在全部六种输入顺序下运行；类型不符、值参数使用 ref、非左值、数组整体传入标量引用均拒绝 |

以下命令记录编译器散列、编译和运行次数及测试结果。

```sh
python3 Test/Pointers/RunTests.py --suite Test/SyntaxAudit --output Test/SyntaxAudit/LanguageResults.json
python3 Test/Pointers/BuildSanitized.py
KRTC=/tmp/KrtC-pointer-sanitized ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 python3 Test/Pointers/RunTests.py --suite Test/SyntaxAudit --output Test/SyntaxAudit/SanitizerLanguageResults.json
KRTC=/tmp/KrtC-pointer-sanitized ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 bash Test/SyntaxAudit/run.sh
```

`LanguageResults.json` 与 `SanitizerLanguageResults.json` 保存原始结果。ASan/UBSan 检查编译器本体，未对生成的机器码插桩，泄漏检查沿用指针套件配置禁用。审计脚本遇到任一失败返回非零状态。

在安装了 `qemu-aarch64` 的 Linux x86-64 环境中，可运行 ARM64 回归。

```sh
(
    set -e
    export KRT_ARM64_RUNNER=qemu-aarch64
    mkdir -p build
    bash Test/SyntaxAudit/run.sh
    for suite in SyntaxAudit Pointers IntegerWidths; do
        python3 Test/Pointers/RunTests.py --suite "Test/$suite" --output "build/arm64-$suite.json"
    done
)
```

`RunTests.py` 为未指定目标的单次编译添加 `target arm64`，并用指定的运行器执行生成的程序。项目构建和显式指定后端的用例沿用原目标。只检查 x86-64 寄存器名的反汇编用例在此模式下跳过。

当前泛型实现针对编译单元内的类实例化；泛型函数、完整约束系统及跨编译单元模板导出不属于这些通过结果。命名空间块的验证也不代表已完成所有 using/别名规则。指针有效性、生命周期与权限边界见 [Pointers/ReadMe.md](../Pointers/ReadMe.md)。
