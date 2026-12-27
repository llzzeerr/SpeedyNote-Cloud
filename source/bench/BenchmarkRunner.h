#pragma once

// ============================================================================
// BenchmarkRunner - Reproducible end-to-end performance benchmarks
// ============================================================================
// Invoked from main() as `speedynote --benchmark ...` on desktop builds.
// Runs deterministic synthetic documents through the real engine code
// (Document, DocumentViewport, MuPdfExporter, BatchOps) and reports per-stage
// wall-clock timings as `[BENCH]` log lines plus an optional JSON file.
//
// See benchmarks/README.md for the methodology and the full stage list.
// ============================================================================

namespace Bench {

/// True when argv requests benchmark mode (`--benchmark` or `--benchmark=...`).
bool isBenchmarkInvocation(int argc, char** argv);

/// Parse `--benchmark*` flags, run the selected suites, emit results.
/// Returns 0 on success, non-zero when a workload validation check failed
/// (e.g. simulated input did not actually modify the document).
int run(int argc, char** argv);

} // namespace Bench
