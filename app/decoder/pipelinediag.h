#pragma once
// The diagnostics payload moved to the plugin SDK, because a pipeline plugin now builds it. This
// header stays so the pages and the tools keep including "pipelinediag.h".

#include <nadir/sdk/Diagnostics.h>

namespace nadirstation {
namespace diag = nadir::sdk::diag;
}
