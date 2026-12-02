#ifndef THREAD_POOL_TASK_PROCESSOR_H
#define THREAD_POOL_TASK_PROCESSOR_H

#include "CesiumAsync/ITaskProcessor.h"

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

/// cesium-native "worker thread" tasks (file reads, glTF/image decoding, mesh
/// baking in prepareInLoadThread) run on this pool instead of inline on the
/// main thread. One pool is shared by every tileset in the process.
class ThreadPoolTaskProcessor final : public CesiumAsync::ITaskProcessor {
public:
	/// Shared instance. Intentionally never destroyed: joining threads while
	/// the library is being unloaded can deadlock on Windows.
	static std::shared_ptr<ThreadPoolTaskProcessor> shared() {
		static auto* instance = new std::shared_ptr<ThreadPoolTaskProcessor>(std::make_shared<ThreadPoolTaskProcessor>());
		return *instance;
	}

	ThreadPoolTaskProcessor() {
		const unsigned hw = std::max(2u, std::thread::hardware_concurrency());
		const unsigned count = std::clamp(hw - 1, 2u, 16u);
		for (unsigned i = 0; i < count; ++i) {
			m_workers.emplace_back([this] { this->run(); });
			m_workers.back().detach();
		}
	}

	void startTask(std::function<void()> f) override {
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			m_tasks.push_back(std::move(f));
		}
		m_condition.notify_one();
	}

private:
	void run() {
		for (;;) {
			std::function<void()> task;
			{
				std::unique_lock<std::mutex> lock(m_mutex);
				m_condition.wait(lock, [this] { return !m_tasks.empty(); });
				task = std::move(m_tasks.front());
				m_tasks.pop_front();
			}
			task();
		}
	}

	std::vector<std::thread> m_workers;
	std::deque<std::function<void()>> m_tasks;
	std::mutex m_mutex;
	std::condition_variable m_condition;
};

#endif // THREAD_POOL_TASK_PROCESSOR_H
