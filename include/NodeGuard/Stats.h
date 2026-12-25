// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <atomic>
#include <cstdint>

namespace NodeGuard
{
	struct StatsSnapshot
	{
		std::uint64_t totalLookups{ 0 };
		std::uint64_t positiveHits{ 0 };
		std::uint64_t negativeHits{ 0 };
		std::uint64_t misses{ 0 };
		std::uint64_t recursiveBypassed{ 0 };
		std::uint64_t parentRejects{ 0 };
		std::uint64_t nameRejects{ 0 };
		std::uint64_t negativeHashRejects{ 0 };
		std::uint64_t concurrentInsertSkips{ 0 };
		std::uint64_t bucketInvalidations{ 0 };
		std::uint64_t globalInvalidations{ 0 };
		std::uint64_t destructorInvalidations{ 0 };
		std::uint64_t verifyChecks{ 0 };
		std::uint64_t verifyMismatches{ 0 };
		bool          autoDisabled{ false };

		[[nodiscard]] std::uint64_t TotalHits() const noexcept
		{
			return positiveHits + negativeHits;
		}

		[[nodiscard]] double HitRatePercent() const noexcept
		{
			return totalLookups > 0
			           ? (static_cast<double>(TotalHits()) * 100.0) / static_cast<double>(totalLookups)
			           : 0.0;
		}
	};

	struct Stats
	{
		std::atomic<std::uint64_t> totalLookups{ 0 };
		std::atomic<std::uint64_t> positiveHits{ 0 };
		std::atomic<std::uint64_t> negativeHits{ 0 };
		std::atomic<std::uint64_t> misses{ 0 };
		std::atomic<std::uint64_t> recursiveBypassed{ 0 };
		std::atomic<std::uint64_t> parentRejects{ 0 };
		std::atomic<std::uint64_t> nameRejects{ 0 };
		std::atomic<std::uint64_t> negativeHashRejects{ 0 };
		std::atomic<std::uint64_t> concurrentInsertSkips{ 0 };
		std::atomic<std::uint64_t> bucketInvalidations{ 0 };
		std::atomic<std::uint64_t> globalInvalidations{ 0 };
		std::atomic<std::uint64_t> destructorInvalidations{ 0 };
		std::atomic<std::uint64_t> verifyChecks{ 0 };
		std::atomic<std::uint64_t> verifyMismatches{ 0 };
		std::atomic<bool>          autoDisabled{ false };

		[[nodiscard]] StatsSnapshot Snapshot() const noexcept
		{
			StatsSnapshot snap;
			snap.totalLookups = totalLookups.load(std::memory_order_relaxed);
			snap.positiveHits = positiveHits.load(std::memory_order_relaxed);
			snap.negativeHits = negativeHits.load(std::memory_order_relaxed);
			snap.misses = misses.load(std::memory_order_relaxed);
			snap.recursiveBypassed = recursiveBypassed.load(std::memory_order_relaxed);
			snap.parentRejects = parentRejects.load(std::memory_order_relaxed);
			snap.nameRejects = nameRejects.load(std::memory_order_relaxed);
			snap.negativeHashRejects = negativeHashRejects.load(std::memory_order_relaxed);
			snap.concurrentInsertSkips = concurrentInsertSkips.load(std::memory_order_relaxed);
			snap.bucketInvalidations = bucketInvalidations.load(std::memory_order_relaxed);
			snap.globalInvalidations = globalInvalidations.load(std::memory_order_relaxed);
			snap.destructorInvalidations = destructorInvalidations.load(std::memory_order_relaxed);
			snap.verifyChecks = verifyChecks.load(std::memory_order_relaxed);
			snap.verifyMismatches = verifyMismatches.load(std::memory_order_relaxed);
			snap.autoDisabled = autoDisabled.load(std::memory_order_relaxed);
			return snap;
		}

		void Reset() noexcept
		{
			totalLookups.store(0, std::memory_order_relaxed);
			positiveHits.store(0, std::memory_order_relaxed);
			negativeHits.store(0, std::memory_order_relaxed);
			misses.store(0, std::memory_order_relaxed);
			recursiveBypassed.store(0, std::memory_order_relaxed);
			parentRejects.store(0, std::memory_order_relaxed);
			nameRejects.store(0, std::memory_order_relaxed);
			negativeHashRejects.store(0, std::memory_order_relaxed);
			concurrentInsertSkips.store(0, std::memory_order_relaxed);
			bucketInvalidations.store(0, std::memory_order_relaxed);
			globalInvalidations.store(0, std::memory_order_relaxed);
			destructorInvalidations.store(0, std::memory_order_relaxed);
			verifyChecks.store(0, std::memory_order_relaxed);
			verifyMismatches.store(0, std::memory_order_relaxed);
			autoDisabled.store(false, std::memory_order_relaxed);
		}
	};
}
