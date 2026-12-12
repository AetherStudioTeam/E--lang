# SelfHost 原生编译器使用指南

从仓库根目录执行下列命令。Linux x86-64 上的日常入口是 `./SelfHost/RunNativeCompiler`，默认调用 `build/selfhost/stage2/program`。它直接读取 Kairote 源文件、生成 KRO，再调用 ArkLink。源码变动后请重新自举，仓库里的旧二进制不会自动更新。

## 自举与磁盘位置

```bash
mkdir -p build/tmp build/cache
export TMPDIR="$PWD/build/tmp" XDG_CACHE_HOME="$PWD/build/cache"
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target KrtC ArkLink -j2
python3 Test/SelfHost/Bootstrap.py --work build/selfhost --low-memory
./SelfHost/RunNativeCompiler -I libs Test/SelfHost/examples/daily.krt -o build/daily
./build/daily
```

- `--low-memory` 让 Linux 上的自编译阶段用工作目录下的临时文件映射承载部分堆。文件在创建后随即解除目录关联，映射在进程退出时释放。系统可回收文件页，匿名内存压力会降低，总 RSS 仍可能接近普通模式。映射使用磁盘空间，写入较慢的磁盘可能增加编译时间。内存充足时可省略此参数。
- 单次原生编译可使用 `KAIROTE_HEAP_FILE="$PWD/build/tmp/heap-$$" ./SelfHost/RunNativeCompiler ...`。提供可写目录下的全新路径。已有文件不会被覆盖，创建失败会报告 `E_HEAP`。可用 `-j2` 限制工程并发度。
- 验收要用到本机回环网络。`build/selfhost/report.json` 中应有 `complete: true`，且 `hashes` 中的 `stage2`、`stage3` 和 `stage4-check` 相同。`--probes-only` 只适用于快速检查。原生验收中断且输入、工具和产物均未改变时，可用 `--resume-native-driver`。
- 若需要独立的项目构建产物，可执行 `./SelfHost/RunNativeCompiler build SelfHost/project.krt -o build/selfhost/KrtProject`。显式 `CompileTogether(true)` 只编译一个合并单元。`CompileTogether(false)` 分文件编译并链接各单元。省略该选项时，驱动合并编译并额外输出可独立编译的对象。详见[工程配置与缓存](Projects.md)。

## 语法和旧程序迁移

将以下代码保存为 `build/example.krt`。

```krt
using System.Console;

delegate int32 Mapper(int32 x);

int32 Next(int32 x) { return x + 1; }

int32 main() {
    (int32, string) p = (41, "Kairote");
    Mapper f = Next;
    Console.WriteLine($"{p.1} {f(p.0)}");
    return 0;
}
```

```bash
./SelfHost/RunNativeCompiler build/example.krt -o build/example
./build/example
```

输出为 `Kairote 42`。元组按值复制，`.0`、`.1` 从零开始编号，支持嵌套、按引用传递元素和跨模块调用。命名委托使用回调签名，可以接收匹配的函数、方法组或 lambda。字符串插值按源码顺序求值，`{{` 和 `}}` 表示字面花括号。字符串和数组的 `.Length` 也可写成 `.Length()`，字符串按 UTF-8 字节计数。

默认模式保留显式 `ref`、虚方法和只读存储规则。迁移 Re.KrtC 旧代码时可按调用启用兼容模式。

```bash
./SelfHost/RunNativeCompiler --compat-rekrtc Test/SyntaxAudit/cases/C75_refparam.krt -o build/ref-demo
./SelfHost/RunNativeCompiler build path/to/project --compat-rekrtc -j2
```

- 可隐式传递类型精确匹配的可写引用，优先选择匹配的按值重载。临时值、只读值和需要数值转换的实参仍不能写回。
- 旧式类实例方法的关键字声明可使用虚派发，未显式声明的 `Exception` 可解析到 `System.Exception`。
- 裸数据指针的取址、解引用、转换、下标、算术及 `stackalloc` 需要 `unsafe(using krt.mem;)` 或 `point` 块。其他 FFI 权限不授予内存访问。在这个范围内，旧代码可用 `&p` 取得局部 `let p` 指针变量本身的地址，经二级指针修改它。直接给 `p` 赋值仍会报错。
- 普通整数二元运算保留较宽操作数的位数和符号。等宽时任一操作数为无符号，结果就为无符号。移位保留左侧类型。裸指针位移采用整数的低 64 位，详见[指针规则](Pointers.md#地址算术与布局)。
- 驱动向工程 worker 传递该选项并区分缓存。旧式 `function`、`func`、`fn` 声明自身返回整数值时使用 `int64` 结果。嵌套函数的返回语句不影响外层签名。浮点、宽整数及其他结果请写明确的返回类型。
- `void` 可作无返回值函数的结果，也可构成 `void*`。`void` 变量、字段、数组元素及 `Box<void>` 这样的值类型实参会被拒绝。

其他原生语法包括锯齿数组、多基类构造与虚派发、泛型虚方法、默认接口方法与显式接口实现、`async`、`await`、异步迭代与清理。具体示例见 [test_language_completion.py](../../Test/SelfHost/test_language_completion.py) 和 [test_async_runtime.py](../../Test/SelfHost/test_async_runtime.py)。

## 内存与跨模块约定

托管对象支持垃圾回收、终结器和主动 `delete`。主动释放使所有别名失效。文件、套接字、外部缓冲区等资源仍应按各自的释放契约处理。

| 值 | 索引与所有权 |
| --- | --- |
| 托管数组或已知长度的固定数组 | 负索引或越过上界以状态 70 退出。托管数组基址按原类型转回时保留长度和身份。 |
| 外部地址显式转换为 `T[]` | 创建借用视图。未知长度时 `Length` 为 0，非负索引的实际可用范围由调用方保证。`delete` 只释放视图，原地址仍由原分配方管理。 |
| 裸指针和字符串 | 不能依赖数组上界检查。不要写入只读字符串的底层存储。 |

`stackalloc` 在截断、按元素大小相乘和对齐前检查动态长度。零长度合法，但没有可读写元素。负数或超出地址计算范围的长度使程序以状态 70 退出。兼容模式还会在编译时拒绝直接写出的负整数字面量。长度检查不能保证系统有足够的栈空间。

把视图传给外部 C 函数或系统调用时会使用底层地址。Windows 目标使用平台服务实现内存、控制台和进程退出。Linux 原始系统调用号不能直接移植到 Windows。

**托管运行时协议为 9。** 旧协议的托管 KRO 需要和依赖一起重新编译。混合链接会报告 `E_RUNTIME_ABI`，保留之前的输出。该协议和[模块 ABI2、ABI3、ABI4](ModuleAbi.md) 分别校验。对外 C 边界使用明确的 `extern "C"` 签名，内部 Kairote 调用约定与 C 调用约定有区别。

## 工具与回归

- `-O0` 至 `-O3` 选择优化级别，默认 `-O2`。`-c` 只生成 KRO，`--check` 检查输入，`-g` 生成调试信息，`--source-prefix-map FROM TO` 固定源码身份。`--source-limit BYTES` 和 `--diagnostic-limit N` 设置驱动预算。解析器每次最多保留 64 条语法诊断。
- `--platform linux-x64|windows-x64|minios-x64` 选择目标平台。`--shared` 用于共享库。MiniOS 支持常规 `argc/argv` 入口和接收原始命令块的 `main(int64 arguments, int64 environment)`。后者只在 MiniOS 可用。用 [MiniOS 验收脚本](MiniOS.md) 的 `--guest-source-root /home/krt` 可让宿主机的源码和构建文件留在项目目录，路径映射指向虚拟机内存盘。
- `pkg pack`、`pkg restore`、`pkg list` 接受工程目录。还原时可传入 `--registry` 指定本地目录或 HTTPS 地址。`--locked` 要求现有 `kairote.lock` 与归档一致。示例见 [test_packages.py](../../Test/SelfHost/test_packages.py)。
- 引导脚本将 Linux 的种子适配代码拼接到 Stage 0 输入。改动 `SelfHost/Runtime/*.krt.inc` 或可嵌入的宿主代码后，执行 `python3 SelfHost/Runtime/Embed.py --write` 同步编译器内置源码，再用无参数形式检查一致性。

```bash
export SELFHOST_COMPILER="$PWD/build/selfhost/stage2/program"
export ARKLINK="$PWD/build/ArkLink/ArkLink"
python3 SelfHost/Runtime/Embed.py
python3 -m unittest Test.SelfHost.test_compatibility Test.SelfHost.test_array_views \
  Test.SelfHost.test_tuples Test.SelfHost.test_delegates Test.SelfHost.test_interpolation
python3 Test/SelfHost/RunStandardLibrary.py --compiler "$SELFHOST_COMPILER" --levels 0,1,2,3
python3 Test/SelfHost/CompareDaily.py --selfhost "$SELFHOST_COMPILER" --fail-on-wrong
```

## 在 Linux 上隔离运行 Wine 测试

需要 Wine、Xvfb、xauth、GNU timeout 和 MinGW-w64。沿用上面的环境变量，先准备 Windows 版 ArkLink 和编译器。

```bash
cmake -S ArkLink -B build/arklink-win64 -DCMAKE_SYSTEM_NAME=Windows \
  -DCMAKE_C_COMPILER=x86_64-w64-mingw32-gcc -DCMAKE_BUILD_TYPE=Release
cmake --build build/arklink-win64 --target ArkLink -j2
mapfile -d '' inputs < <(find SelfHost/Compiler -type f -name '*.krt' -print0 | LC_ALL=C sort -z)
./SelfHost/RunNativeCompiler --platform windows-x64 -O2 "${inputs[@]}" SelfHost/Main.krt \
  -c -o build/selfhost/windows.kro
"$ARKLINK" build/selfhost/windows.kro --target pe -o build/selfhost/KrtProject.exe
export SELFHOST_WINDOWS_COMPILER="$PWD/build/selfhost/KrtProject.exe"
export SELFHOST_WINDOWS_LINKER="$PWD/build/arklink-win64/ArkLink.exe"
python3 Test/SelfHost/RunWine.py --work build/wine
```

在 Windows 上直接调用 `build/selfhost/KrtProject.exe` 时，驱动默认寻找仓库里的 `build/ArkLink/ArkLink.exe`，也可以传 `--linker build/arklink-win64/ArkLink.exe`。下方是从仓库根目录运行的 PowerShell 示例。

```powershell
.\build\selfhost\KrtProject.exe Test/SelfHost/examples/daily.krt --linker build/arklink-win64/ArkLink.exe -o build/daily.exe
.\build\daily.exe
```

[RunWine.py](../../Test/SelfHost/RunWine.py) 使用独立虚拟显示器、Wine 前缀和服务进程。临时 C 盘和 HOME 位于 `--work`，要求 Unix 权限的前缀元数据和 X 授权文件临时放在 `/tmp`，结束时清理。可设置 `SELFHOST_TEST_ARTIFACT_DIR` 留存命令和输出。若要验证新旧托管协议的混合链接，请另设 `SELFHOST_RUNTIME8_COMPILER` 指向产生旧协议对象的 Linux 编译器。缺少旧编译器时该项会跳过。

同时设置 `SELFHOST_COMPILER` 和 `ARKLINK` 时，Windows 自举用例会在 Linux 上交叉编译相同的源码。两端在编译前用 `--source-prefix-map` 统一源码路径，避免 Wine 的盘符进入模块元数据。用例比较两端完整 KRO 与 PE 的 SHA-256，再运行 Windows 自举生成的编译器和示例程序。越界访问、未捕获异常和空虚方法调用等负例会检查预期退出码。
