#include <braft/util.h>
#include <bthread/bthread.h>

namespace braft {

void run_closure_in_bthread(google::protobuf::Closure* closure, bool in_pthread) {
  if (!closure) {
    return;
  }

  const auto* attr = in_pthread ? &BTHREAD_ATTR_PTHREAD : &BTHREAD_ATTR_NORMAL;
  const auto run = [](void* arg) -> void* {
    static_cast<google::protobuf::Closure*>(arg)->Run();
    return nullptr;
  };

  bthread_t thread;
  if (bthread_start_background(&thread, attr, run, closure) != 0) {
    closure->Run();
  }
}

}  // namespace braft
