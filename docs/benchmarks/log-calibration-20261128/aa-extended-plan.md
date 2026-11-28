# One bounded repeatability extension

The frozen 20,000-record A/A matrix (160 observations, same binary)
showed measurement repeatability insufficient for a natural close
speedup claim. In the preselected buffered/4/2048 cell the same code
produced a 0.663 median close ratio, 0.138–6.179 range; snapshot queue
size and close time strongly covary. The original data, code and
candidate acceptance criteria remain unchanged.

Before any production candidate is implemented, make one new
repeatability comparison only: unchanged binary 33239b8, same
filesystem and affinity 0,1,2,3, eight cells, 10 alternating pairs,
100,000 total records and 256 MiB queue budget. Workload length changes
to make process startup/host scheduling effects a smaller share; the
larger queue covers all normal synthetic records. No performance effect
will be inferred from A/A; no outlier selection and no repeated retries.
This is a separate workload, not a replacement for or artificial pass
of the first matrix. If identical-code differences still reach the
proposed effect or tail guardrails, defer natural-workload candidate
admission. A fixed equal-backlog ordinary mechanism diagnostic may
separately identify flush cost but cannot substitute for the natural
matrix's regression gates.
