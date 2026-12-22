# Native GPU measurements

Trace each reported metric from its DevAPI field to the engine timer or counter and its draw boundaries. Keep the scope, units and raw field name with the samples. A whole-frame GPU query cannot establish the absolute cost of a single pass. When a host returns the last resolved pass time, accept it only when its sample sequence advances. Treat unsupported, stale and missing results as unavailable.

Validate a new pass timer with a matching run that omits just the draws inside its scope. The segment should approach its empty cost while the frame still includes other work. Compare equal simulation steps, camera, resolution, census and poses on the verified adapter. Record binary and pack identity, warm-up and capture mode. Repeat timing comparisons in both orders and report the spread.

Use a separate frame capture to count actual GL calls and inspect their draw ranges, buffers and upload sizes. Check frame identity, trace coverage and overflow before summing. Label submitted upload bytes, calculated payload sizes and hardware memory traffic separately. Report DRAM bandwidth only when an appropriate hardware counter supplies the bytes and the measurement interval.
