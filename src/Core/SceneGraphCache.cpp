// SPDX-License-Identifier: GPL-3.0-or-later
#include "NodeGuard/SceneGraphCache.h"

#include <memory>

namespace NodeGuard
{
	namespace
	{
		std::atomic<std::uint64_t> g_nextInstanceId{ 1 };
	}

	SceneGraphCache::SceneGraphCache(const Config& a_config) :
		instanceId_(g_nextInstanceId.fetch_add(1, std::memory_order_relaxed)),
		config_(a_config)
	{
		for (auto& bucket : bucketEpochs_) {
			bucket.store(1, std::memory_order_relaxed);
		}
	}

	void SceneGraphCache::Configure(const Config& a_config) noexcept
	{
		config_ = a_config;
		InvalidateAll();
	}

	EpochToken SceneGraphCache::CaptureEpoch(std::uintptr_t a_root) const noexcept
	{
		EpochToken token;
		token.globalEpoch = globalEpoch_.load(std::memory_order_acquire);
		token.bucketEpoch = bucketEpochs_[BucketIndex(a_root)].load(std::memory_order_acquire);
		return token;
	}

	void SceneGraphCache::InvalidateBucket(std::uintptr_t a_nodePtr) noexcept
	{
		const std::uint32_t next = bucketEpochs_[BucketIndex(a_nodePtr)].fetch_add(1, std::memory_order_acq_rel) + 1;
		stats_.bucketInvalidations.fetch_add(1, std::memory_order_relaxed);
		if (next == 0) {
			// Guard against 32-bit epoch wraparound aliasing.
			InvalidateAll();
		}
	}

	void SceneGraphCache::InvalidateAll() noexcept
	{
		globalEpoch_.fetch_add(1, std::memory_order_acq_rel);
		stats_.globalInvalidations.fetch_add(1, std::memory_order_relaxed);
	}

	ThreadTable& SceneGraphCache::GetThreadTable()
	{
		thread_local std::unique_ptr<ThreadTable> t_table;
		if (!t_table) {
			t_table = std::make_unique<ThreadTable>();
		}
		return *t_table;
	}

	std::uint32_t& SceneGraphCache::RecursionDepth() noexcept
	{
		thread_local std::uint32_t t_depth = 0;
		return t_depth;
	}
}
