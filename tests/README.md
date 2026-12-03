# Klina 产品测试

本目录只包含当前产品行为的测试，不恢复 P5.x、FRO、历史视觉基线或旧验收报告。

## 构建矩阵

模块测试（不构建渲染与桌面端）：

```bash
cmake -S . -B build-test-modules \
  -DCMAKE_BUILD_TYPE=Debug \
  -DKLINA_BUILD_RENDERING=OFF \
  -DKLINA_BUILD_ASSISTANT=OFF \
  -DKLINA_BUILD_TESTS=ON
cmake --build build-test-modules --parallel
ctest --test-dir build-test-modules --output-on-failure
```

完整应用测试（macOS，包含 DisplayHost / 语音 / TTS）：

```bash
cmake -S . -B build-test-app \
  -DCMAKE_BUILD_TYPE=Debug \
  -DKLINA_BUILD_RENDERING=ON \
  -DKLINA_BUILD_ASSISTANT=ON \
  -DKLINA_BUILD_TESTS=ON
cmake --build build-test-app --parallel
ctest --test-dir build-test-app --output-on-failure
```

`klina_display` 与 `klina_voice` 只在 `KLINA_BUILD_ASSISTANT=ON` 时存在，
因此它们的测试只属于完整应用矩阵。M6 起 manifest/路径/符号链接/大小/SHA-256
的校验核心位于 `modules/artifacts`，测试（`cpp/test_artifacts.cpp`）随模块
矩阵运行；桌面 DisplayHost 与 daemon 读取服务共用同一实现。

## 报告

```bash
python3 tests/run_tests.py --build-dir build-test-modules
# 同时发布给 Console Test Center（$KLINA_RUNTIME_DIR/test-reports/）
KLINA_RUNTIME_DIR=/tmp/klina-run \
  python3 tests/run_tests.py --build-dir build-super --publish
```

报告写入 `<build-dir>/test-report/`：

- `junit.xml`：CTest 原始 JUnit。
- `summary.json`：机器可读汇总（`klina.test-report.v1`；环境、命令、
  总数、通过/失败/跳过/不可用、失败摘要）。
- `summary.md`：人类可读汇总。

`--publish` 只把同一份 JSON 原子复制到运行目录，不执行额外测试。Console 的
“测试中心”页通过 `GET /api/tests` 只读列出这些报告；目录缺失或报告损坏显示为
不可用，绝不显示为通过。Console 不提供运行测试的按钮，测试仍由上面的显式命令执行。

## 约定

- C++ 使用仓库内 `tests/third_party/doctest/doctest.h`，不在构建时下载。
- Python 使用标准库 `unittest`。
- 测试只使用临时目录或 `:memory:` SQLite，不读写真实用户数据。
- 默认不访问网络、真实模型、真实设备或用户文件。
- 新增功能必须在同一里程碑补测试，不得推迟到 M8。
