#pragma once
#include "ui_wakeup.hpp"
#include "energy_counter.hpp"
#include <mutex>
#include <optional>
#include <thread>
namespace codec_gui::gui {
struct EnergyAccessResult {
	std::shared_ptr<EnergyCounter> counter;
	std::string error;
};
class EnergyAccess {
	UiWakeup* wakeup_;
	std::mutex mutex_;
	std::optional<EnergyAccessResult> result_;
	std::jthread worker_;
  public:
	explicit EnergyAccess(UiWakeup* wakeup = nullptr) : wakeup_(wakeup) {}
	~EnergyAccess() { cancel(); }
	void request(const std::filesystem::path& helper = {});
	void cancel();
	std::optional<EnergyAccessResult> take_result();
};
} // namespace codec_gui::gui
