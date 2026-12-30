#pragma once

#include <cerrno>
#include <system_error>
#include <sys/eventfd.h>
#include <unistd.h>

namespace codec_gui::gui {
	// Coalesce worker notifications. Only the UI thread drains the counter,
	// before inspecting the result queues so concurrent publications stay visible.
	class UiWakeup {
		int fd_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
	public:
		UiWakeup() {
			if (fd_ == -1) throw std::system_error(errno, std::generic_category(), "eventfd");
		}
		~UiWakeup() { close(fd_); }
		UiWakeup(const UiWakeup&) = delete;
		UiWakeup& operator=(const UiWakeup&) = delete;

		int fd() const { return fd_; }
		void notify() const noexcept {
			while (eventfd_write(fd_, 1) < 0 && errno == EINTR) {}
		}
		void consume() const noexcept {
			eventfd_t count;
			while (eventfd_read(fd_, &count) < 0 && errno == EINTR) {}
		}
	};
}
