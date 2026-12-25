// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "NodeGuard/Config.h"
#include "NodeGuard/Stats.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace NodeGuard
{
	inline constexpr std::size_t   kEpochBucketCount = 1024;
	inline constexpr std::size_t   kTlsSetCount = 2048;
	inline constexpr std::size_t   kTlsWays = 2;
	inline constexpr std::uint32_t kMaxParentWalkDepth = 64;

	static_assert((kEpochBucketCount & (kEpochBucketCount - 1)) == 0, "kEpochBucketCount must be a power of 2");
	static_assert((kTlsSetCount & (kTlsSetCount - 1)) == 0, "kTlsSetCount must be a power of 2");

	struct CacheEntry
	{
		std::uintptr_t root{ 0 };
		std::uintptr_t namePtr{ 0 };
		// Bit 0 == 0: positive NiAVObject* pointer; Bit 0 == 1: negative (HashCaseInsensitive64 | 1ULL).
		std::uintptr_t resultOrNegHash{ 0 };
		std::uint32_t  bucketEpoch{ 0 };
		std::uint32_t  frameStamp{ 0 };
	};
	static_assert(sizeof(CacheEntry) == 32);

	struct alignas(64) CacheSet
	{
		CacheEntry ways[kTlsWays];
	};
	static_assert(sizeof(CacheSet) == 64);

	struct ThreadTable
	{
		CacheSet      sets[kTlsSetCount]{};
		std::uint64_t ownerInstanceId{ 0 };
		std::uint32_t localGlobalEpoch{ 0 };
		std::uint32_t verifyCounter{ 0 };
		std::uint64_t pad[6]{};
	};

	struct EpochToken
	{
		std::uint32_t globalEpoch{ 0 };
		std::uint32_t bucketEpoch{ 0 };

		[[nodiscard]] bool operator==(const EpochToken&) const noexcept = default;
	};

	[[nodiscard]] constexpr std::uint64_t SplitMix64(std::uint64_t a_x) noexcept
	{
		a_x += 0x9E3779B97F4A7C15ULL;
		a_x = (a_x ^ (a_x >> 30U)) * 0xBF58476D1CE4E5B9ULL;
		a_x = (a_x ^ (a_x >> 27U)) * 0x94D049BB133111EBULL;
		return a_x ^ (a_x >> 31U);
	}

	[[nodiscard]] constexpr std::size_t BucketIndex(std::uintptr_t a_ptr) noexcept
	{
		return static_cast<std::size_t>(SplitMix64(a_ptr) & (kEpochBucketCount - 1));
	}

	[[nodiscard]] constexpr std::size_t SetIndex(std::uintptr_t a_root, std::uintptr_t a_namePtr) noexcept
	{
		return static_cast<std::size_t>(
			SplitMix64(a_root ^ (a_namePtr * 0x9E3779B97F4A7C15ULL)) & (kTlsSetCount - 1));
	}

	[[nodiscard]] inline std::uint64_t HashCaseInsensitive64(std::string_view a_text) noexcept
	{
		constexpr std::uint64_t kOffsetBasis = 14695981039346656037ULL;
		constexpr std::uint64_t kPrime = 1099511628211ULL;

		std::uint64_t hash = kOffsetBasis;
		for (const char ch : a_text) {
			unsigned char c = static_cast<unsigned char>(ch);
			if (c >= 'A' && c <= 'Z') {
				c = static_cast<unsigned char>(c + ('a' - 'A'));
			}
			hash ^= static_cast<std::uint64_t>(c);
			hash *= kPrime;
		}
		return hash;
	}

	class SceneGraphCache
	{
	public:
		explicit SceneGraphCache(const Config& a_config = Config{});

		void Configure(const Config& a_config) noexcept;
		[[nodiscard]] const Config& GetConfig() const noexcept { return config_; }

		[[nodiscard]] StatsSnapshot GetStats() const noexcept { return stats_.Snapshot(); }
		void ResetStats() noexcept { stats_.Reset(); }
		void RecordDestructorInvalidation() noexcept
		{
			stats_.destructorInvalidations.fetch_add(1, std::memory_order_relaxed);
		}

		[[nodiscard]] EpochToken CaptureEpoch(std::uintptr_t a_root) const noexcept;
		void InvalidateBucket(std::uintptr_t a_nodePtr) noexcept;
		void InvalidateAll() noexcept;

		template <class GetParentFn>
		void InvalidateChain(std::uintptr_t a_startNode, GetParentFn&& a_getParent) noexcept
		{
			if (a_startNode == 0) {
				return;
			}

			std::uintptr_t cur = a_startNode;
			for (std::uint32_t depth = 0; depth < kMaxParentWalkDepth; ++depth) {
				InvalidateBucket(cur);
				cur = a_getParent(cur);
				if (cur == 0) {
					return;
				}
			}

			// Reached depth cap (deep or cyclic graph): fall back to global invalidation for safety.
			InvalidateAll();
		}

		// Zero-overhead templated lookup executing the exact same hot path in plugin and unit tests.
		template <class CallOrigFn, class CheckNameFn, class GetParentFn, class GetNameBytesFn, class OnMismatchFn>
		[[nodiscard]] std::uintptr_t LookupOrCompute(
			std::uintptr_t   a_root,
			std::uintptr_t   a_namePtr,
			std::uint32_t    a_currentFrame,
			CallOrigFn&&     a_callOrig,
			CheckNameFn&&    a_checkResultNameMatches,
			GetParentFn&&    a_getParent,
			GetNameBytesFn&& a_getNameBytes,
			OnMismatchFn&&   a_onMismatch)
		{
			if (!config_.enabled || stats_.autoDisabled.load(std::memory_order_relaxed) || a_root == 0) {
				return a_callOrig(a_root);
			}

			std::uint32_t& recursionDepth = RecursionDepth();
			if (recursionDepth > 0) {
				stats_.recursiveBypassed.fetch_add(1, std::memory_order_relaxed);
				return a_callOrig(a_root);
			}

			struct RecursionGuard
			{
				std::uint32_t& depth;
				explicit RecursionGuard(std::uint32_t& a_depth) noexcept : depth(a_depth) { ++depth; }
				~RecursionGuard() noexcept { --depth; }
			};

			stats_.totalLookups.fetch_add(1, std::memory_order_relaxed);

			ThreadTable&        table = GetThreadTable();
			const std::uint32_t curGlobal = globalEpoch_.load(std::memory_order_acquire);
			if (table.ownerInstanceId != instanceId_ || table.localGlobalEpoch != curGlobal) {
				std::memset(table.sets, 0, sizeof(table.sets));
				table.ownerInstanceId = instanceId_;
				table.localGlobalEpoch = curGlobal;
				table.verifyCounter = 0;
			}

			const std::uint32_t curBucket = bucketEpochs_[BucketIndex(a_root)].load(std::memory_order_acquire);
			CacheSet&           set = table.sets[SetIndex(a_root, a_namePtr)];

			for (std::size_t way = 0; way < kTlsWays; ++way) {
				CacheEntry& entry = set.ways[way];
				if (entry.root != a_root || entry.namePtr != a_namePtr || entry.bucketEpoch != curBucket) {
					continue;
				}

				const bool isNegative = (entry.resultOrNegHash & 1ULL) != 0;
				if (!isNegative) {
					if ((a_currentFrame - entry.frameStamp) > config_.positiveMaxFrameAge) {
						break;  // Expired — fall through to miss and replace.
					}

					const std::uintptr_t resultPtr = entry.resultOrNegHash;
					if (!a_checkResultNameMatches(resultPtr)) {
						entry.root = 0;
						stats_.nameRejects.fetch_add(1, std::memory_order_relaxed);
						break;
					}

					if (config_.verifyParentChain) {
						std::uintptr_t walk = resultPtr;
						bool           connected = false;
						for (std::uint32_t depth = 0; depth <= kMaxParentWalkDepth; ++depth) {
							if (walk == a_root) {
								connected = true;
								break;
							}
							if (walk == 0) {
								break;
							}
							walk = a_getParent(walk);
						}
						if (!connected) {
							entry.root = 0;
							stats_.parentRejects.fetch_add(1, std::memory_order_relaxed);
							break;
						}
					}

					if (way == 1) {
						const CacheEntry tmp = set.ways[0];
						set.ways[0] = entry;
						set.ways[1] = tmp;
					}

					stats_.positiveHits.fetch_add(1, std::memory_order_relaxed);

					if (config_.verifyEveryN > 0 && (++table.verifyCounter % config_.verifyEveryN) == 0) {
						stats_.verifyChecks.fetch_add(1, std::memory_order_relaxed);
						std::uintptr_t actual = 0;
						{
							RecursionGuard guard{ recursionDepth };
							actual = a_callOrig(a_root);
						}
						if (actual != resultPtr) {
							HandleMismatch(a_root, resultPtr, actual, a_onMismatch);
							return actual;
						}
					}
					return resultPtr;
				}

				if (!config_.cacheNegativeLookups) {
					entry.root = 0;
					break;
				}

				if ((a_currentFrame - entry.frameStamp) > config_.negativeMaxFrameAge) {
					break;  // Expired — fall through to miss and replace.
				}

				const std::uintptr_t expectedTag = static_cast<std::uintptr_t>(HashCaseInsensitive64(a_getNameBytes()) | 1ULL);
				if (entry.resultOrNegHash != expectedTag) {
					entry.root = 0;
					stats_.negativeHashRejects.fetch_add(1, std::memory_order_relaxed);
					break;
				}

				if (way == 1) {
					const CacheEntry tmp = set.ways[0];
					set.ways[0] = entry;
					set.ways[1] = tmp;
				}

				stats_.negativeHits.fetch_add(1, std::memory_order_relaxed);

				if (config_.verifyEveryN > 0 && (++table.verifyCounter % config_.verifyEveryN) == 0) {
					stats_.verifyChecks.fetch_add(1, std::memory_order_relaxed);
					std::uintptr_t actual = 0;
					{
						RecursionGuard guard{ recursionDepth };
						actual = a_callOrig(a_root);
					}
					if (actual != 0) {
						HandleMismatch(a_root, 0, actual, a_onMismatch);
						return actual;
					}
				}
				return 0;
			}

			// Cache miss path.
			stats_.misses.fetch_add(1, std::memory_order_relaxed);
			const EpochToken epochBefore = CaptureEpoch(a_root);

			std::uintptr_t actual = 0;
			{
				RecursionGuard guard{ recursionDepth };
				actual = a_callOrig(a_root);
			}

			const EpochToken epochAfter = CaptureEpoch(a_root);
			if (epochBefore != epochAfter) {
				stats_.concurrentInsertSkips.fetch_add(1, std::memory_order_relaxed);
				return actual;
			}

			if (actual != 0) {
				if ((actual & 1ULL) == 0) {
					InsertEntry(set, CacheEntry{ a_root, a_namePtr, actual, epochAfter.bucketEpoch, a_currentFrame });
				}
			} else if (config_.cacheNegativeLookups) {
				const std::uintptr_t negTag = static_cast<std::uintptr_t>(HashCaseInsensitive64(a_getNameBytes()) | 1ULL);
				InsertEntry(set, CacheEntry{ a_root, a_namePtr, negTag, epochAfter.bucketEpoch, a_currentFrame });
			}

			return actual;
		}

	private:
		static void InsertEntry(CacheSet& a_set, const CacheEntry& a_entry) noexcept
		{
			if (a_set.ways[0].root == a_entry.root && a_set.ways[0].namePtr == a_entry.namePtr) {
				a_set.ways[0] = a_entry;
				return;
			}
			if (a_set.ways[1].root == a_entry.root && a_set.ways[1].namePtr == a_entry.namePtr) {
				a_set.ways[1] = a_set.ways[0];
				a_set.ways[0] = a_entry;
				return;
			}
			a_set.ways[1] = a_set.ways[0];
			a_set.ways[0] = a_entry;
		}

		template <class OnMismatchFn>
		void HandleMismatch(
			std::uintptr_t a_root,
			std::uintptr_t a_predicted,
			std::uintptr_t a_actual,
			OnMismatchFn&& a_onMismatch)
		{
			const std::uint64_t mismatches = stats_.verifyMismatches.fetch_add(1, std::memory_order_relaxed) + 1;
			InvalidateAll();

			bool triggeredAutoDisable = false;
			if (config_.maxMismatchesBeforeDisable > 0 && mismatches >= config_.maxMismatchesBeforeDisable) {
				triggeredAutoDisable = !stats_.autoDisabled.exchange(true, std::memory_order_acq_rel);
			}

			a_onMismatch(a_root, a_predicted, a_actual, mismatches, triggeredAutoDisable);
		}

		[[nodiscard]] static ThreadTable&   GetThreadTable();
		[[nodiscard]] static std::uint32_t& RecursionDepth() noexcept;

		std::uint64_t                                             instanceId_{ 0 };
		Config                                                    config_{};
		Stats                                                     stats_{};
		std::atomic<std::uint32_t>                                globalEpoch_{ 1 };
		std::array<std::atomic<std::uint32_t>, kEpochBucketCount> bucketEpochs_{};
	};
}
