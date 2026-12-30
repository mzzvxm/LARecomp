#include "dev_requests.h"

int main() {
    mc::DevRequests requests;
    requests.Queue("sample", "3");
    requests.Queue("flag", "");
    requests.Queue("sample", "7");
    if (!requests.Take("Sample").empty() || requests.Pending().size() != 2) return 1;
    if (requests.Take("flag") != "1" || requests.Take("sample") != "7") return 2;
    if (!requests.Empty() || !requests.Take("sample").empty()) return 3;
}
