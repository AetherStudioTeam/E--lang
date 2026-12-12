# 语法一致性验收

目标是逐项覆盖 Re.KrtC 实际接受并正确执行的语法。SelfHost 已能编译完整自身源码，也已补入构造函数、集合、命名空间、泛型、异常和更多数值类型；这仍不表示全部语言能力与 Re.KrtC 等价。

## 验收规则

- 原版依据是 `Re.KrtC/src/Compiler/Frontend/Parser/` 的可达入口及实际执行结果；Token 或 AST 枚举存在不构成支持证据。
- 解析需要保留声明、类型、参数、子表达式及源码位置。跳过 Token 或平衡大括号不能算成功实现。
- 正例分别验证 AST、绑定和实际程序行为；负例必须在有限时间内拒绝，且失败不得留下可误用的新产物。
- 自编译另行验证完整源码生成后续编译器、跨代固定点和执行结果。Stage 1 探针通过不能替代完整自举。

## 已有执行验证的范围

| 能力 | 当前范围 | 主要证据 |
| --- | --- | --- |
| Lexer 词表 | 与 C 词表数值一致的 299 个细分类 Token；244 个关键字/类型拼写，全部 2–128 偶数整数位宽和 52 个运算符/标点。调用方使用 category 保留语法形状分类。 | `test_lexer_vocabulary.py`，详见 [TokenVocabulary.md](TokenVocabulary.md) |
| Parser 结构和恢复 | 独立 typed AST 探针、类型子节点、源码顺序 namespace/using 节点、块作用域；多条诊断、语句/声明同步和错误后的合法 AST。 | `test_parser.py`，详见 [Parser.md](Parser.md) |
| 类与构造 | 字段、方法、重载、隐式 this、构造参数/ref、字段初始化、默认初始化；对象方法和字段参与原生生成。 | `test_native_collections.py`、`test_native_binding.py` |
| 单类继承 | 基类字段前缀布局、构造链与初始化顺序、base 成员访问、向上转换、限定/泛型基类，以及保留实际派生类型的异常捕获。 | `test_inheritance.py` |
| 虚方法与接口 | virtual/override/abstract、抽象实现检查、base 直接调用、泛型类虚方法；类和装箱结构体的多接口实现、接口继承/泛型接口/约束、签名检查、接口数组和异常引用。运行时描述符支持不同编译模块的派发。 | `test_virtual_dispatch.py`、`test_interfaces.py`、`test_boxing.py`、`test_module_abi.py` |
| 数组字面量与 foreach | `[...]`、初始化表达式中的 `{...}`、上下文类型和推断、空数组、对象/字符串元素；直接/间接调用、构造与重载逐元素匹配字面量，保留元素完整类型和源码求值顺序；数组/字符串遍历、一次求值、作用域、嵌套与循环跳转。 | `test_native_collections.py`、`test_contextual_arguments.py` |
| 通用迭代器 | 普通成员绑定的 GetEnumerator、MoveNext、Current 和可选 Dispose；类、结构体、接口、泛型、扩展方法及可变状态；完整值复制、闭包循环变量、所有出口清理和装箱游标释放。 | `test_iterators.py`、`test_iterator_boxing.py`，见 [Iterators.md](Iterators.md) |
| 惰性生成器 | yield return/yield break、独立游标、局部状态、嵌套循环/switch、try/finally、提前 Dispose、异常与闭包；声明接口支持标准 IEnumerable/IEnumerator 和用户协议；跨模块闭泛型实例及提供方静态初始化。 | `test_generators.py`、`test_generator_modules.py`、`test_runtime_http.py` |
| 装箱和运行时转换 | object 的值箱与引用包装、结构体接口载荷派发、精确类型拆箱、独立结构体副本、is 模式；类/接口显式转换检查实际继承和实现关系，失败通过普通异常展开。 | `test_boxing.py`、`test_runtime_types.py`，见 [Boxing.md](Boxing.md) |
| 分组调用与类型转换 | 名称绑定后消歧 (Type)(operand) 与 (callback)(argument)，保留完整后缀求值优先级；嵌套转换、using、类型参数、重载探测恢复和线性语法树。 | `test_parenthesized_casts.py` |
| 命名空间 | 文件级、块级、嵌套作用域、限定类型和自由函数名称、using、类型/命名空间别名，以及重复和歧义诊断。 | `test_namespaces.py`、`test_driver.py` |
| 泛型 | 类、函数及方法的具体实例生成；显式参数与已有推断规则、嵌套实例、构造、静态调用、ref、数组、每个具体类型独立的静态字段、where 类型及无参构造约束。 | `test_native_generics.py`、`test_generic_statics.py`、`test_generic_constraints.py` |
| 异常 | 跨函数 throw、类/基类匹配及标量精确匹配的 catch、多个 catch、catch-all、rethrow、finally；覆盖正常出口、未匹配异常、catch 内抛出及 return/break/continue。 | `test_native_exceptions.py` |
| switch | 选择器一次求值、表达式标签按顺序比较、default、分组标签与顺序贯穿、嵌套循环的 break/continue、finally 清理；整数、字符串/null、字符、浮点和 128 位数值。 | `test_native_switch.py` |
| 数值 | 2–128 偶数整数位宽及符号规则，含 66–126 位的精度截断、符号扩展和自增；float32/float64 的字面量、运算、比较、转换与存储。宽整数采用完整 16 字节值存储、调用者提供的返回缓冲区及函数帧内表达式快照，保留求值顺序和递归调用的独立结果。 | `test_native_numeric.py`、`test_native_floating.py`、`test_wide_precision.py`、`test_wide_lifetimes.py` |
| 二进制字面量 | `0b`/`0B`、64/128 位整数、枚举与运算，缺少数字、非法数字/后缀和 128 位溢出诊断。 | `test_binary_literals.py`、`test_lexer.krt` |
| 全局状态与回调 | 可变全局量/静态字段、初始化顺序、函数与静态方法取址、类型化函数指针、间接调用和 ref。 | `test_globals_functions.py` |
| 闭包与 lambda | function/func/fn 的表达式与块体、上下文参数、完整返回类型；共享词法 cell、嵌套与逃逸捕获、循环/模式/catch 作用域、结构体与宽整数布局、所有退出清理及手动 delete；原生 SSA/r10 和独立 KRO fn2 契约。 | `test_closures.py`、`test_closure_patterns.py`、`test_closure_inference.py`、`test_http_server.py`；语义及验收范围见 [Closures.md](Closures.md) |
| 空值运算 | `??` 右结合、结果完整类型与右侧懒求值；`?.`、`?[...]` 整条未分组后缀链的单次接收者求值与短路，零值结果、结构体/固定数组独立复制，以及动态选择回调的参数名契约。 | `test_nullable_operators.py`、`test_nested_callback_contracts.py`、`test_http_server.py`；语义见 [README](../../SelfHost/README.md#空值运算与循环变量) |
| 循环变量与 void 值 | 普通声明和 foreach 共用 var/auto/let 推断，完整 char 元素类型与只读结构体防御副本；void 调用可单独执行，不能被当作其他表达式的值。 | `test_foreach_bindings.py`、`test_void_values.py` |
| 指针空值与层级 | 源码顺序后缀、完整内外空值层、泛型回调、精确 ref、非空类型模式，以及直接/间接调用的一致匹配。规范元素布局用于指针算术和索引更新。 | `test_indirect_arguments.py`、`test_struct_pointer_layout.py`，见 [Pointers.md](Pointers.md) |
| 不可达语句 | 合法早返回按 CFG 出口生成；完整函数体仍验证名称、类型和循环/选择目标，保留 switch 贯穿及 finally 清理。 | `test_control_flow.py` |
| 内联值与字符串更新 | 结构体、嵌套固定数组、固定数组泛型值的复制与隐藏返回槽；无隐式布尔转换的值不能作为控制条件。字符串 `+=` 保留左值一次求值和原值捕获，支持局部量、字段、数组元素、ref、null。 | `test_struct_values.py`、`test_fixed_generic_values.py`、`test_aggregate_conditions.py`、`test_string_compound.py` |
| 恢复的语义路径 | 块级 using 隔离和模块别名、继承循环路径、多函数诊断、命名数组、auto/var/let、只读局部量、point、前后自增、is 类型模式和原生 print。 | `test_semantic_restoration.py` |
| 驱动与库 | 原生 CLI、多文件、源码导入、文件边界、位置诊断、工程构建/缓存；真实仓库标准库使用原有契约测试验收。 | `test_native_driver.py`、`test_driver.py`、`test_project.py`、`RunStandardLibrary.py` |
| 独立模块 ABI | KRO 声明与开放泛型导入、稳定的 class/struct/interface/enum 身份与布局契约、方法和构造函数、类型化异常、静态存储和独立模块初始化；消费者无须提供方原始源码。 | `test_module_abi.py`、`test_generator_modules.py`、`test_runtime_http.py`，见 [ModuleAbi.md](ModuleAbi.md) |
| 元组、委托与插值 | 按值复制，嵌套元素读写，引用参数，方法组绑定，嵌套插值及从左到右求值。 | `test_tuples.py`、`test_delegates.py`、`test_interpolation.py` |
| 类型和派发 | 多基类、菱形共享、泛型虚方法、默认接口方法、显式实现、目标类型推断与锯齿数组。 | `test_language_completion.py` |
| 异步执行 | 任务、异步生成器、暂停和恢复、异常、异步清理与真实 I/O。 | `test_async_runtime.py`、`test_async_io.py`、`test_async_http_server.py` |
| 托管内存 | GC、异常终结器、线程根、外部数组视图、托管数组边界。 | `test_managed_gc.py`、`test_managed_finalizers.py`、`test_array_views.py` |
| 旧语法 | `--compat-rekrtc`、隐式引用、旧式虚派发、异常名称、指针权限与位移、窄整数提升。 | `test_compatibility.py` 和 `Test/SyntaxAudit/cases` |
| 工程与外部调用 | 分单元链接、包缓存与锁文件、C 签名、动态链接、跨目标执行。 | `test_project_units.py`、`test_packages.py`、`test_native_ffi.py`、`test_windows_native.py` |

表中测试位于 `Test/SelfHost/`。它们证明所断言的行为，不证明整行能力已经覆盖原版的所有变体。字符串索引、Length 和 foreach 使用 UTF-8 字节语义。

三元分支使用独立 `alternate`，循环体使用独立 `body`，避免与兄弟节点链混用。类型、泛型参数和命名空间作用域进入绑定与实例化过程；未使用模板不会被当作已生成的机器码函数。

## 兼容范围和运行时约束

- [使用指南](NativeCompiler.md)列出了默认规则和可选的 Re.KrtC 兼容模式。兼容模式仍要求引用指向类型精确匹配的可写存储，已存储的数组与 `ref` 参数不允许协变。
- [模块 ABI](ModuleAbi.md)校验 ABI2、ABI3 和 ABI4 记录。当前托管运行时协议为 9，旧协议托管对象需要重新编译。外部函数需要明确的 C 签名和目标平台支持。
- `foreach` 支持数组、字符串和通用迭代协议。[生成器](Iterators.md)支持匿名函数形式和异步迭代，暂停时保留清理状态。跨暂停借用栈地址仍受限制。
- 类和接口异常按实际继承和实现关系匹配，标量、枚举和结构体按精确类型匹配。未捕获异常以状态 70 退出。空接收者的虚方法或接口调用以状态 126 退出。
- 托管动态数组和已知长度的定长数组会检查负索引和上界。外部地址转成的无长度数组视图检查空值和负索引，调用方负责底层容量和生命周期。裸指针和字符串索引没有托管数组的上界检查。
- 原生编译支持 `-O0` 到 `-O3`，默认 `-O2`。语言和标准库回归分别验收，不能仅从固定点判定全部 C 编译器行为一致。

## 运行证据

```sh
python3 -m unittest Test.SelfHost.test_parser Test.SelfHost.test_contract Test.SelfHost.test_lexer
python3 -m unittest Test.SelfHost.test_native_collections Test.SelfHost.test_native_generics \
  Test.SelfHost.test_native_exceptions Test.SelfHost.test_inheritance Test.SelfHost.test_namespaces
python3 Test/SelfHost/Bootstrap.py
python3 Test/SelfHost/RunStandardLibrary.py --compiler build/selfhost/stage2/program --levels 0,1,2,3
```

`test_parser` 包含实际类型 AST 前瞻、using frame、源码顺序节点、错误同步/多条诊断、后续有效声明及 64 条错误上限，并保留函数、分支、循环和转换等子节点。AST 探针支持 `SELFHOST_COMPILER`，可以运行原生生成后的 parser 程序；套件中的独立种子回归仍直接调用 `KRTC`。探针使用实际组件的依赖闭包，`CompilerState.krt` 与 `ErrorReports.krt` 提供完整共享状态和诊断记录，避免记录字段引入无关运行算法；这些属于解析结构证据。集合、泛型、异常和命名空间测试支持 `SELFHOST_COMPILER`，可显式指定已生成的 Stage 2 进行执行验证。

自举报告 `build/selfhost/report.json` 记录实际源码与工具哈希、Stage 2/3/4 固定点、各代正例运行、重复负例诊断和原生 CLI 测试。只有 Stage 0 的种子输入由测试脚本拼接；后续各代直接通过原生 CLI 读取原始 Kairote 文件，依赖加载、工程配置、缓存、诊断和链接调用全部参与自编译。Python 仅用于测试与证据记录。标准库报告位于 `build/selfhost-standard-library/report.json`，具体命令可用 `--work` 选择其他目录。应使用与当前源码一致的报告，不能把旧报告的通过数量当作当前验收结论。

工程配置见 [Projects.md](Projects.md)，日常使用差分结果见 [DailyUseComparison.md](DailyUseComparison.md)。
