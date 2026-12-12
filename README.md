# 电容探头换线试算库（cap_probe）

面向“接地盒 + 三方形电极 + 分组短接/悬空/恒压源”的二维静电场逐步试算。
交付内容：

- **无第三方依赖的 C++17 求解库**（静态 `libcap_probe.a` 与动态 `libcap_probe.so`），
  同时提供稳定的 **C ABI**（`include/cap_probe/cap_probe.h`），台架可直接链接；
- **C++ 台架示例** `bench/bench.cpp` 与**纯 C 链接示例** `examples/link_check.c`；
- **HTTP 试算服务**（`service/`，纯 POSIX socket + 内置 JSON）与
  **Dockerfile / docker-compose.yml**，`docker compose up --build` 即可启动；
- **复现/自测脚本** `scripts/selfcheck.sh`、`scripts/assert_canonical.py`、
  `scripts/stress_api.py` 与 Python 客户端/ctypes 绑定；
- 已生成的验证证据在 [`evidence/selfcheck/`](evidence/selfcheck/summary.md)
  （锚点、跳过状态、电荷守恒、RSS）与 [`evidence/stress/`](evidence/stress/stress_report.md)。

---

## 1. 题目语义与三个锚点的正确读法（关键）

区域为 `[0,16]×[0,16]`，边界接地；介质 `ε=1`、无自由电荷。电极 A/B/C 边长 2、
边与盒壁平行，中心横坐标固定为 4/8/12，中心纵坐标 `yA,yB,yC` 为 3～13 的整数。

每一步重新分组：同组电极短接（等势）；每组要么悬空（其总电荷等于**上次通过状态**中
组内各极电荷之和），要么接 −3～3 V 恒压源。每步在**试算网格**与**加密一倍网格**上
各解一次，返回各极试算电压、单位长度电荷以及 B 在两网格下的电压；**细网格下
`|V_B| > 1 V` 时该步标记 `skipped`，状态不提交，后续步骤从上次通过的状态继续。**

给定的 y=8 规范序列是特意用来演示跳过机制的：

| 步 | 接法 | 细网格 B（本库默认 N=128/256） | 题给锚点 | 误差 | 门限判定 |
|---|---|---:|---:|---:|---|
| 1 | AB 短接悬空（初始电荷 0），C=+3 V | **+0.933229 V** | **+0.932** | +1.23 mV | `0.933 ≤ 1` → **通过，提交 q₁** |
| 2 | BC 短接悬空（`Q=q_B¹+q_C¹`），A 接地 | **+1.633869 V** | **+1.631** | +2.87 mV | `1.634 > 1` → **标记跳过，状态停在 q₁** |
| 3 | B 单独悬空（保留**上次通过状态** q_B¹≈−2.4006），A、C 接地 | **−0.495304 V** | **−0.493** | −2.30 mV | `−0.495` 在内 → 通过 |

因此第三锚点 −0.493 V 并不是“按第 2 步场内重新分配后的 q_B²（≈+5.05）”计算
（那样 B 应为约 +1.04 V），而是**第 2 步因 1.631 V 超量程被跳过后，第 3 步从
第 1 步通过状态继续**，B 携带的是第 1 步的 q_B¹（约 −2.39～−2.40）。本库严格实现
这一状态机，三个细网格读数在默认网格下均落在 5 mV 容差内（最大偏差 2.87 mV），
`/canonical` 与 `bench --json` 会逐项给出判定。

> 说明：锚点是题目参考求解器在其细网格上的读数（三位小数）。本库采用收敛的
> 节点有限差分 + 电容矩阵归约；把默认网格提到 N=256/512 时三值分别为
> 0.932374 / 1.632243 / −0.493716，最大偏差仅 1.24 mV；但该高精度档在本原型中
> 峰值内存约 83 MiB，故不作为默认。库内置 64 MiB 内存守卫，默认档实测峰值
> **约 21.4 MiB**（最终自测 `peak_rss_kib=21888`）。

---

## 2. 数值方法

1. **均匀节点网格**：`h=16/N`，默认试算 `N=128`（h=0.125）、细网格 `N=256`
   （h=0.0625）。所有给定 y 与电极边坐标均为整数，在默认/常用网格上与网格线对齐。
2. 电极方形区域内的网格节点作为导体节点，电位等于所属组电位；外框节点为 0 V
   Dirichlet。介质内点满足五点 Laplace 方程，算子为对称正定 CSR 矩阵
   （对角 4、邻点 −1）。
3. 每个网格只做 **3 次电容基解**（某电极置 1 V、其余电极与盒壁置 0）：
   CSR + **IC(0) 不完全 Cholesky 预条件 CG**（相对残差 ≤1e-11）。
4. 单位长度电荷由跨越电极边界的网格链通量求和得到
   `q_e = Σ_links (V_e − V_邻点)`（ε=1；h 在梯度与面长度中相消）。
   三次基解构成离散**电容矩阵 C[e][f]**（满足互易对称，y=8 时
   C_AB=C_BC≈−1.757、C_AC≈−0.083、C_BB≈4.847，细网格）。
5. 任意分组步归结为 **K≤3 的组电压线性方程组** `A V_g = b`：
   - 电压组：`V_g = 源电压`；
   - 悬空组：`Σ_{e∈g} q_e = Σ_{g'} (Σ_{e∈g,f∈g'} C[e][f]) V_{g'} = Q_g`，
     `Q_g = Σ_{e∈g} state_q[e]`，`state_q` 为上次通过步提交的**试算网格返回电荷**。
   高斯主元消元后即得各极 V、q。整个 1～32 步序列每会话只建一次 C，后续步为
   3×3 小解，32 步序列端到端约 1.3～1.7 s（含两个网格的 6 次基解）。
6. 状态机：每步同时解粗/细两网格；以细网格 B 判定 `|V_B|>1`；通过则提交
   粗网格 q（与本步返回的 `charge_coarse` 完全同一批 double，留存和误差为 0，
   远优于 1e-7）；跳过则状态不变，结果仍完整返回该尝试步的试算值与 `skipped=true`。

物理一致性旁证：y=3 与 y=13 的扫描结果关于 y=8 镜像相同；非对称
`(3,8,13)` 与 `(13,8,3)` 经 A↔C 反射后完全相同（见
[`evidence/stress/stress_report.md`](evidence/stress/stress_report.md)）。

---

## 3. 目录结构

```
include/cap_probe/cap_probe.hpp   C++ 主 API（类/结构/状态机）
include/cap_probe/cap_probe.h     稳定 C ABI（台架可直接 #include 链接）
src/cap_core.cpp                  FD/ICCG/电容矩阵/分组归约/跳过状态机
src/c_api.cpp                     C ABI 实现
src/json_min.hpp                  零依赖 JSON 解析/序列化（bench 与服务共用）
bench/bench.cpp                   C++ 台架：规范序列 + 全部断言 + RSS，--json
examples/link_check.c             纯 C 台架：链接 libcap_probe.so 跑规范序列
examples/canonical_request.json   HTTP /api/v1/solve 的规范请求样例
service/http.hpp                  极简 POSIX HTTP/1.1 服务 + 健康检查客户端
service/main.cpp                  HTTP 路由、JSON/DSL 解析、报告序列化
client/cap_probe_client.py        仅用标准库的 HTTP 客户端
client/cap_probe_ctypes.py        ctypes 绑定（直接加载 .so 跑规范序列）
scripts/selfcheck.sh              一键构建+台架+C/FFI+HTTP 验证（支持 --output-dir）
scripts/assert_canonical.py      响应 JSON 的锚点/跳过/守恒断言
scripts/stress_api.py             y=3..13 扫描 + 3 个种子的 32 步随机序列压测
Makefile / CMakeLists.txt         构建（Makefile 为主，零第三方依赖）
Dockerfile / .dockerignore / docker-compose.yml
evidence/selfcheck/               本次自测证据（bench.json、HTTP 响应、日志、summary）
evidence/stress/                  y 扫描与 32 步压测报告
```

---

## 4. 构建与台架链接

要求 g++≥11（C++17；本机为 Debian g++ 12.2）与 make；无需任何第三方库。

```bash
make            # 生成 build/libcap_probe.a、build/libcap_probe.so、
                # build/cap_probe_bench、build/cap_probe_service、build/link_check
make check      # 跑 C++ bench(--json) 与纯 C 链接检查
make selfcheck  # 等价于 scripts/selfcheck.sh（含 HTTP 全链路）
```

### 4.1 C++ 台架

```cpp
#include "cap_probe/cap_probe.hpp"
using namespace capprobe;
std::array<int,3> y{8,8,8};
auto steps = canonical_steps();          // 也可自行构造 StepSpec 向量
GridConfig cfg;                          // 默认 N=128/256
std::vector<StepResult> rs;
Status st = solve_sequence(y, steps, cfg, rs);
// rs[k].b_voltage_fine / charge_coarse / skipped / state_charge ...
```

直接链接：

```bash
g++ -std=c++17 -O2 -Iinclude your_bench.cpp build/libcap_probe.a -pthread -o your_bench
# 或动态：
g++ -std=c++17 -O2 -Iinclude your_bench.cpp -Lbuild -lcap_probe \
    -Wl,-rpath,$PWD/build -pthread -o your_bench
```

增量会话 API（同一 y 建一次模型，逐 `step()` 喂入并由库维护跳过状态）：
`build_models()` + `Chain::apply()`，或 C ABI 的
`cap_session_create / cap_session_step / cap_session_destroy`。

### 4.2 纯 C 台架

`examples/link_check.c` 演示 `cap_probe_run()`；`make linkcheck` 已构建并运行，
输出三个锚点与留存漂移全部 PASS。也可 `make install PREFIX=/usr/local` 安装头文件与库。

### 4.3 运行自带台架

```bash
./build/cap_probe_bench            # 人类可读表 + 12 项检查
./build/cap_probe_bench --json     # 机器报告（含 peak_rss_kib 与逐项 pass）
./build/link_check                 # C ABI 规范序列检查
python3 -I client/cap_probe_ctypes.py
```

---

## 5. HTTP 服务与 Docker Compose

### 5.1 本地直接运行

```bash
./build/cap_probe_service                 # 默认 0.0.0.0:8080（PORT 环境变量可改）
./build/cap_probe_service --port 18080
./build/cap_probe_service --healthcheck --port 8080   # 容器/脚本健康探测
curl -sS http://127.0.0.1:8080/healthz
curl -sS -X POST http://127.0.0.1:8080/api/v1/solve \
     -H 'Content-Type: application/json' \
     --data @examples/canonical_request.json
curl -sS -X POST http://127.0.0.1:8080/canonical     # 内置规范序列 + 锚点判定
```

### 5.2 Docker Compose

```bash
docker compose up --build            # 构建多阶段镜像并在 8080 启动
docker compose ps
docker compose logs -f
curl -sS http://127.0.0.1:8080/healthz
```

镜像 Builder 阶段用 `gcc:12-bookworm` 执行与本机一致的 `make`；Runtime 阶段为
`debian:bookworm-slim`，只复制以 `-static-libstdc++ -static-libgcc` 链接的服务二进制
（`ldd` 仅依赖 libc/libm）。Compose 健康检查直接调用服务二进制的 `--healthcheck`，
不依赖镜像内 curl/wget。宿主端口可用 `HOST_PORT` 覆盖。

> 本开发容器内没有 docker CLI / daemon（无 `/var/run/docker.sock`），因此未在此处
> 实际执行镜像构建；Dockerfile 的构建步骤与已通过的原生 `make` 完全相同，服务二进制
> 已在本机原生完成全部 HTTP 验证。

### 5.3 HTTP 请求契约

`POST /api/v1/solve`（别名 `/solve`、`/api/solve`）：

```json
{
  "y": [8, 8, 8],
  "grid": { "coarse_intervals": 128, "refine_factor": 2 },
  "steps": [
    { "groups": [
      { "electrodes": ["A", "B"], "mode": "float" },
      { "electrodes": ["C"], "mode": "voltage", "voltage": 3.0 } ] }
  ]
}
```

约束：`y` 为三个 3～13 的整数（也接受 `yA/yB/yC`）；`steps` 1～32 个；每步 1～3 个
组且 A/B/C 恰好各属一组；`mode` 为 `"float"`（悬空）或 `"voltage"`（恒压，
`voltage∈[-3,3]`，接地写 0）。`grid` 可省略；`coarse_intervals` 允许 16～192，
细网格自动 ×`refine_factor`（默认 2，且细网格 ≤384 以守住 64 MiB 工作内存）。

为兼容不同台架写法，解析层还接受：电极 id 用 `0/1/2` 或 `"A"/"B"/"C"`、
`members/ids` 键、布尔 `floating:true`、电压键 `v/value/source`、
`mode:"ground"/"gnd"`（=0 V），以及每步紧凑 DSL 字符串（如 `"AB;C=3"`、
`"BC;A=0"`、`"B;A=0;C=0"`）。非法输入返回 HTTP 400 与 `{"ok":false,"error":...}`；
求解器故障返回 500。

响应（节选，完整字段见 `evidence/selfcheck/http_canonical.json`）：

```json
{
  "ok": true, "version": "1.0.0", "y": [8,8,8],
  "grid": {"coarse_intervals": 128, "fine_intervals": 256, "refine_factor": 2},
  "gate_voltage_v": 1.0,
  "steps": [
    {"index": 1, "skipped": false,
     "electrodes": [{"name":"A","voltage":0.935393,"charge":2.400571}, ...],
     "voltage_coarse": [...], "charge_coarse": [...],
     "voltage_fine": [...], "charge_fine": [...],
     "b_voltage_coarse": 0.935393, "b_voltage_fine": 0.933229,
     "state_charge": [2.400571, -2.400571, 12.06829],
     "floating_group_q": [0.0]},
    {"index": 2, "skipped": true, "b_voltage_fine": 1.633869, ...},
    {"index": 3, "skipped": false, "b_voltage_fine": -0.495304,
     "floating_group_q": [-2.400571], ...}
  ]
}
```

`POST /canonical` 返回同样结构并附加 `canonical_anchor_check`（逐项误差/判定）与
`canonical_all_pass`。`GET /healthz` 返回存活状态；`GET /` 返回端点说明。

---

## 6. 自测与验证证据

一键自测（支持题目要求的输出目录参数）：

```bash
scripts/selfcheck.sh                         # 输出到 $SOLO_CHECK_OUTPUT_DIR 或 mktemp
scripts/selfcheck.sh --output-dir /workspace/evidence/selfcheck
```

它依次执行：`make clean && make`；C++ bench（人类表 + JSON，含 12 项断言与 RSS）；
纯 C 链接检查；Python ctypes FFI；启动服务并做 healthcheck、规范请求断言
（`scripts/assert_canonical.py`）、`/canonical` 锚点判定、非法 y/越界电压的 400、
DSL/别名请求；最后生成 `summary.md`。本次运行结果：**SELF-CHECK PASSED（rc=0）**。

关键证据文件：

- [`evidence/selfcheck/summary.md`](evidence/selfcheck/summary.md)：锚点误差表与结论；
- [`evidence/selfcheck/bench.json`](evidence/selfcheck/bench.json)：完整逐步结果、
  12 项 checks、`peak_rss_kib=21888`（21.4 MiB < 64 MiB）；
- [`evidence/selfcheck/http_canonical.json`](evidence/selfcheck/http_canonical.json)：
  HTTP 服务真实响应；
- [`evidence/selfcheck/link_check.txt`](evidence/selfcheck/link_check.txt)、
  [`ctypes.txt`](evidence/selfcheck/ctypes.txt)：C ABI 与 ctypes 链接验证；
- [`evidence/stress/stress_report.md`](evidence/stress/stress_report.md)：
  y=3..13 全扫描 + 非对称 y + 3 个种子的 32 步随机序列（共 96 步随机接法，
  账目检查 0 错误）。

锚点判定（默认网格，容差 5 mV）：三值误差分别为 **+1.23 / +2.87 / −2.30 mV**；
跳过模式 `[否, 是, 否]` 与题设序列一致；跨跳过步的电荷留存漂移为 **0.0e+00**
（要求 ≤1e-7）。

---

## 7. 约定与边界

- 电荷/电压采用题目归一化单位（ε=1、盒边长 16）；电压数值与题给 V 一致，
  电荷为单位长度量，电荷守恒按库内 double 精确结转。
- 默认网格在精度（锚点余量）、耗时（规范序列约 1.3～2.2 s）与 64 MiB 内存之间
  取平衡；需要更高精度可在请求/配置中提高 `coarse_intervals`（上限 192，
  细网格上限 384，内存守卫）。
- 门限严格按题面“细网格 B 超出 ±1 V”实现为 `|V_B_fine| > 1.0`；恰等 1 V 不跳过。
- 服务为每请求独立构建模型、无共享可变状态；`scripts/stress_api.py` 的连续请求
  未发现账目错误或异常增长。
