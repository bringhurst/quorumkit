// Pass a copy of a sink to each place that observes an event.
#pragma once

#include <memory>

namespace witness {

template <typename Event>
class Sink {
 public:
  // A default sink ignores events.
  Sink() = default;

  // The recorder must outlive every copy of the sink.
  template <typename Recorder>
  static Sink To(Recorder& recorder) noexcept {
    Sink sink;
    sink.recorder_ = std::addressof(recorder);
    sink.record_ = [](void* target, const Event& event) noexcept {
      auto& out = *static_cast<Recorder*>(target);
      static_assert(noexcept(out.Record(event)));
      out.Record(event);
    };

    return sink;
  }

  // Check before doing expensive work to build an event.
  bool Enabled() const noexcept { return record_ != nullptr; }

  // The recorder borrows the event until Record returns.
  void Emit(const Event& event) const noexcept {
    if (record_) {
      record_(recorder_, event);
    }
  }

 private:
  void* recorder_ = nullptr;
  void (*record_)(void*, const Event&) noexcept = nullptr;
};

}  // namespace witness
