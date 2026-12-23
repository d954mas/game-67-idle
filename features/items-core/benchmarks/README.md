# Items pipeline benchmark

The authoring loop — evaluate, validate, build, one-edit apply, rebuild — is
what this measures. Reproduce the current Windows result with:

```powershell
cmake -S ai_studio/feature_testing/consumer -B ai_studio/feature_testing/consumer/build/items-benchmark-release -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang
node ai_studio/dev_environment/python_run.mjs features/items-core/benchmarks/benchmark_items_pipeline.py --project-root ai_studio/feature_testing/consumer --build-dir ai_studio/feature_testing/consumer/build/items-benchmark-release --out features/items-core/benchmarks/results/windows-pipeline-2026-10-18.json
node ai_studio/dev_environment/python_run.mjs features/items-core/benchmarks/benchmark_items_pipeline_test.py
```

The runner uses a copied editable fixture and temporary build outputs. It does
not modify game or template authoring sources. The profile is a Windows
measurement, including native process-tree RSS; cross-platform CI verifies
behavior and builds but is not presented as a second performance profile.

Most of a command's time is the start of a fresh evaluator process. That process
is the isolation, so a persistent evaluator or a cache is not worth its state.
The current CLI consumer measurement is
[`results/windows-cli-2026-10-18.json`](results/windows-cli-2026-10-18.json).
