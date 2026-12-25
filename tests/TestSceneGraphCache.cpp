// SPDX-License-Identifier: GPL-3.0-or-later
#include "NodeGuard/SceneGraphCache.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <new>
#include <random>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace
{
	bool EqualsIgnoreCase(std::string_view a_lhs, std::string_view a_rhs) noexcept
	{
		if (a_lhs.size() != a_rhs.size()) {
			return false;
		}
		for (std::size_t i = 0; i < a_lhs.size(); ++i) {
			if (std::tolower(static_cast<unsigned char>(a_lhs[i])) !=
			    std::tolower(static_cast<unsigned char>(a_rhs[i]))) {
				return false;
			}
		}
		return true;
	}

	struct MockStringSlot
	{
		std::string text;
	};

	struct MockNode
	{
		std::string            name;
		MockNode*              parent{ nullptr };
		std::vector<MockNode*> children;
	};

	std::uintptr_t GetMockParent(std::uintptr_t a_ptr) noexcept
	{
		if (a_ptr == 0) {
			return 0;
		}
		return reinterpret_cast<std::uintptr_t>(reinterpret_cast<const MockNode*>(a_ptr)->parent);
	}

	MockNode* RawGetObjectByName(MockNode* a_root, std::string_view a_query) noexcept
	{
		if (!a_root) {
			return nullptr;
		}
		if (EqualsIgnoreCase(a_root->name, a_query)) {
			return a_root;
		}
		for (MockNode* child : a_root->children) {
			if (MockNode* found = RawGetObjectByName(child, a_query)) {
				return found;
			}
		}
		return nullptr;
	}

	// Mimics Skyrim's recursive NiNode::GetObjectByName calling back through the hooked entry point.
	MockNode* CachedGetObjectByName(
		NodeGuard::SceneGraphCache& a_cache,
		MockNode*                   a_root,
		const MockStringSlot&       a_query,
		std::uint32_t               a_frame,
		std::function<void(std::uintptr_t, std::uintptr_t, std::uintptr_t, std::uint64_t, bool)> a_onMismatch = nullptr)
	{
		const std::uintptr_t rootPtr = reinterpret_cast<std::uintptr_t>(a_root);
		const std::uintptr_t namePtr = reinterpret_cast<std::uintptr_t>(a_query.text.c_str());

		auto onMismatch = [&](std::uintptr_t r, std::uintptr_t p, std::uintptr_t a, std::uint64_t c, bool d) {
			if (a_onMismatch) {
				a_onMismatch(r, p, a, c, d);
			}
		};

		const std::uintptr_t result = a_cache.LookupOrCompute(
			rootPtr,
			namePtr,
			a_frame,
			[&](std::uintptr_t a_nodePtr) -> std::uintptr_t {
				MockNode* node = reinterpret_cast<MockNode*>(a_nodePtr);
				if (!node) {
					return 0;
				}
				if (EqualsIgnoreCase(node->name, a_query.text)) {
					return a_nodePtr;
				}
				for (MockNode* child : node->children) {
					if (MockNode* found = CachedGetObjectByName(a_cache, child, a_query, a_frame, a_onMismatch)) {
						return reinterpret_cast<std::uintptr_t>(found);
					}
				}
				return 0;
			},
			[&](std::uintptr_t a_resPtr) -> bool {
				return EqualsIgnoreCase(reinterpret_cast<const MockNode*>(a_resPtr)->name, a_query.text);
			},
			GetMockParent,
			[&]() -> std::string_view {
				return a_query.text;
			},
			onMismatch);

		return reinterpret_cast<MockNode*>(result);
	}

	struct MockScene
	{
		std::vector<std::unique_ptr<MockNode>> owned;
		MockNode*                              root{ nullptr };

		MockNode* MakeNode(std::string a_name, MockNode* a_parent = nullptr)
		{
			auto node = std::make_unique<MockNode>();
			node->name = std::move(a_name);
			node->parent = a_parent;
			MockNode* raw = node.get();
			if (a_parent) {
				a_parent->children.push_back(raw);
			}
			owned.push_back(std::move(node));
			return raw;
		}
	};

	void AttachChildHooked(NodeGuard::SceneGraphCache& a_cache, MockNode* a_parent, MockNode* a_child)
	{
		a_cache.InvalidateChain(reinterpret_cast<std::uintptr_t>(a_child), GetMockParent);
		a_cache.InvalidateChain(reinterpret_cast<std::uintptr_t>(a_parent), GetMockParent);
		a_child->parent = a_parent;
		a_parent->children.push_back(a_child);
		a_cache.InvalidateChain(reinterpret_cast<std::uintptr_t>(a_parent), GetMockParent);
	}

	void DetachChildHooked(NodeGuard::SceneGraphCache& a_cache, MockNode* a_parent, MockNode* a_child)
	{
		a_cache.InvalidateChain(reinterpret_cast<std::uintptr_t>(a_parent), GetMockParent);
		auto& ch = a_parent->children;
		ch.erase(std::remove(ch.begin(), ch.end(), a_child), ch.end());
		a_child->parent = nullptr;
		a_cache.InvalidateChain(reinterpret_cast<std::uintptr_t>(a_parent), GetMockParent);
	}

	void SetAtHooked(NodeGuard::SceneGraphCache& a_cache, MockNode* a_parent, std::size_t a_idx, MockNode* a_child)
	{
		a_cache.InvalidateChain(reinterpret_cast<std::uintptr_t>(a_child), GetMockParent);
		a_cache.InvalidateChain(reinterpret_cast<std::uintptr_t>(a_parent), GetMockParent);
		if (a_parent->children[a_idx]) {
			a_parent->children[a_idx]->parent = nullptr;
		}
		a_parent->children[a_idx] = a_child;
		if (a_child) {
			a_child->parent = a_parent;
		}
		a_cache.InvalidateChain(reinterpret_cast<std::uintptr_t>(a_parent), GetMockParent);
	}

	// Zero-overhead hot-path call matching NodeHooks.cpp (no std::function).
	MockNode* CachedGetObjectByNameFast(
		NodeGuard::SceneGraphCache& a_cache,
		MockNode*                   a_root,
		const MockStringSlot&       a_query,
		std::uint32_t               a_frame)
	{
		const std::uintptr_t rootPtr = reinterpret_cast<std::uintptr_t>(a_root);
		const std::uintptr_t namePtr = reinterpret_cast<std::uintptr_t>(a_query.text.c_str());

		const std::uintptr_t result = a_cache.LookupOrCompute(
			rootPtr,
			namePtr,
			a_frame,
			[&](std::uintptr_t a_nodePtr) -> std::uintptr_t {
				return reinterpret_cast<std::uintptr_t>(
					RawGetObjectByName(reinterpret_cast<MockNode*>(a_nodePtr), a_query.text));
			},
			[&](std::uintptr_t a_resPtr) -> bool {
				return EqualsIgnoreCase(reinterpret_cast<const MockNode*>(a_resPtr)->name, a_query.text);
			},
			GetMockParent,
			[&]() -> std::string_view {
				return a_query.text;
			},
			[](std::uintptr_t, std::uintptr_t, std::uintptr_t, std::uint64_t, bool) {});

		return reinterpret_cast<MockNode*>(result);
	}

	// Builds a realistic 400-node XPMSE-like skeleton + 250-bone physics wig/armor tree (650 nodes total).
	MockScene BuildRealisticCharacterTree(MockNode*& a_outShallowBone, MockNode*& a_outDeepWigBone)
	{
		MockScene scene;
		scene.root = scene.MakeNode("NPC Root [Root]");

		MockNode* npc = scene.MakeNode("NPC", scene.root);
		MockNode* com = scene.MakeNode("NPC COM [COM ]", npc);
		MockNode* pelvis = scene.MakeNode("NPC Pelvis [Pelv]", com);
		MockNode* spine = scene.MakeNode("NPC Spine [Spn0]", pelvis);
		MockNode* spine1 = scene.MakeNode("NPC Spine1 [Spn1]", spine);
		MockNode* spine2 = scene.MakeNode("NPC Spine2 [Spn2]", spine1);
		MockNode* neck = scene.MakeNode("NPC Neck [Neck]", spine2);
		MockNode* head = scene.MakeNode("NPC Head [Head]", neck);
		a_outShallowBone = spine1;

		// Add ~390 skeleton/weapon/armor/limb bones (reaching 400 core skeleton nodes).
		std::vector<MockNode*> hubs{ pelvis, spine, spine1, spine2, neck, head };
		int                    created = static_cast<int>(scene.owned.size());
		for (int i = 0; created < 400; ++i) {
			MockNode* parent = hubs[static_cast<std::size_t>(i) % hubs.size()];
			MockNode* bone = scene.MakeNode("NPC_ExtraBone_" + std::to_string(i), parent);
			if (i % 7 == 0 && hubs.size() < 24) {
				hubs.push_back(bone);
			}
			++created;
		}

		// Attach 250 dynamic wig/cloth physics bones under Head across 10 strands of depth 25 (<= 64).
		MockNode* wigRoot = scene.MakeNode("HDT_Wig_Root", head);
		MockNode* lastDeep = wigRoot;
		int       wigCreated = 1;
		for (int strand = 0; strand < 10 && wigCreated < 250; ++strand) {
			MockNode* prev = wigRoot;
			for (int seg = 0; seg < 25 && wigCreated < 250; ++seg) {
				prev = scene.MakeNode("HDT_Hair_S" + std::to_string(strand) + "_Seg" + std::to_string(seg), prev);
				lastDeep = prev;
				++wigCreated;
			}
		}
		a_outDeepWigBone = lastDeep;
		return scene;
	}
}

TEST_CASE("Positive lookup caching avoids recursive thrashing", "[SceneGraphCache]")
{
	NodeGuard::Config cfg{};
	cfg.verifyEveryN = 0;
	NodeGuard::SceneGraphCache cache{ cfg };

	MockNode* shallow = nullptr;
	MockNode* deep = nullptr;
	MockScene scene = BuildRealisticCharacterTree(shallow, deep);

	MockStringSlot query{ deep->name };
	MockNode*      first = CachedGetObjectByName(cache, scene.root, query, 1);
	REQUIRE(first == deep);

	const auto afterMiss = cache.GetStats();
	CHECK(afterMiss.totalLookups == 1);
	CHECK(afterMiss.misses == 1);
	CHECK(afterMiss.positiveHits == 0);
	CHECK(afterMiss.recursiveBypassed > 100);  // Internal DFS steps bypassed cache cleanly.

	MockNode* second = CachedGetObjectByName(cache, scene.root, query, 1);
	REQUIRE(second == deep);

	const auto afterHit = cache.GetStats();
	CHECK(afterHit.totalLookups == 2);
	CHECK(afterHit.positiveHits == 1);
	CHECK(afterHit.misses == 1);
	CHECK(afterHit.recursiveBypassed == afterMiss.recursiveBypassed);
}

TEST_CASE("Negative lookup caching and BSStringPool pointer-reuse ABA protection", "[SceneGraphCache]")
{
	NodeGuard::Config cfg{};
	cfg.verifyEveryN = 0;
	cfg.cacheNegativeLookups = true;
	NodeGuard::SceneGraphCache cache{ cfg };

	MockScene scene;
	scene.root = scene.MakeNode("NPC Root [Root]");
	MockNode* target = scene.MakeNode("Weapon", scene.root);

	// Use a fixed buffer address to simulate BSStringPool recycling the exact same char* pointer.
	alignas(16) char sharedBuf[64]{};
	strcpy_s(sharedBuf, "MissingBone_XYZ");
	const std::uintptr_t namePtr = reinterpret_cast<std::uintptr_t>(sharedBuf);

	auto runLookup = [&](std::uint32_t a_frame) -> MockNode* {
		const std::uintptr_t res = cache.LookupOrCompute(
			reinterpret_cast<std::uintptr_t>(scene.root),
			namePtr,
			a_frame,
			[&](std::uintptr_t r) {
				return reinterpret_cast<std::uintptr_t>(
					RawGetObjectByName(reinterpret_cast<MockNode*>(r), sharedBuf));
			},
			[&](std::uintptr_t r) {
				return EqualsIgnoreCase(reinterpret_cast<const MockNode*>(r)->name, sharedBuf);
			},
			GetMockParent,
			[&]() -> std::string_view { return sharedBuf; },
			[](std::uintptr_t, std::uintptr_t, std::uintptr_t, std::uint64_t, bool) {});
		return reinterpret_cast<MockNode*>(res);
	};

	CHECK(runLookup(1) == nullptr);
	CHECK(runLookup(1) == nullptr);
	CHECK(cache.GetStats().negativeHits == 1);

	// Reuse the EXACT same namePtr address for an existing bone name!
	strcpy_s(sharedBuf, "Weapon");
	CHECK(runLookup(1) == target);
	CHECK(cache.GetStats().negativeHashRejects == 1);
}

TEST_CASE("Ancestor-chain mutator invalidation isolates sibling actor roots", "[SceneGraphCache]")
{
	NodeGuard::Config cfg{};
	cfg.verifyEveryN = 0;
	NodeGuard::SceneGraphCache cache{ cfg };

	MockScene sceneA;
	sceneA.root = sceneA.MakeNode("ActorA_Root");
	MockNode* aMid = sceneA.MakeNode("MidA", sceneA.root);
	MockNode* aChild = sceneA.MakeNode("ChildA", aMid);

	MockScene sceneB;
	sceneB.root = sceneB.MakeNode("ActorB_Root");
	MockNode* bChild = sceneB.MakeNode("ChildB", sceneB.root);

	// Ensure distinct epoch buckets (true in almost all cases; verify explicitly).
	REQUIRE(NodeGuard::BucketIndex(reinterpret_cast<std::uintptr_t>(sceneA.root)) !=
	        NodeGuard::BucketIndex(reinterpret_cast<std::uintptr_t>(sceneB.root)));

	MockStringSlot qA{ "ChildA" };
	MockStringSlot qB{ "ChildB" };
	MockStringSlot qNew{ "NewWeapon" };

	REQUIRE(CachedGetObjectByName(cache, sceneA.root, qA, 1) == aChild);
	REQUIRE(CachedGetObjectByName(cache, sceneB.root, qB, 1) == bChild);
	REQUIRE(CachedGetObjectByName(cache, sceneA.root, qNew, 1) == nullptr);

	// AttachChild deep under ActorA invalidates ActorA's root, NOT ActorB's root.
	MockNode* newWeapon = sceneA.MakeNode("NewWeapon");
	AttachChildHooked(cache, aMid, newWeapon);

	CHECK(CachedGetObjectByName(cache, sceneB.root, qB, 1) == bChild);
	CHECK(cache.GetStats().positiveHits == 1);

	CHECK(CachedGetObjectByName(cache, sceneA.root, qNew, 1) == newWeapon);

	// DetachChild invalidates again.
	DetachChildHooked(cache, aMid, newWeapon);
	CHECK(CachedGetObjectByName(cache, sceneA.root, qNew, 1) == nullptr);

	// SetAt replaces aChild with newWeapon.
	SetAtHooked(cache, aMid, 0, newWeapon);
	CHECK(CachedGetObjectByName(cache, sceneA.root, qA, 1) == nullptr);
	CHECK(CachedGetObjectByName(cache, sceneA.root, qNew, 1) == newWeapon);
}

TEST_CASE("Destructor invalidation defends against node address reuse (ABA)", "[SceneGraphCache]")
{
	NodeGuard::Config cfg{};
	cfg.verifyEveryN = 0;
	NodeGuard::SceneGraphCache cache{ cfg };

	MockNode root;
	root.name = "Root";

	alignas(MockNode) unsigned char storage[sizeof(MockNode)]{};
	MockNode* child = new (storage) MockNode{ "OldBone", &root, {} };
	root.children.push_back(child);

	MockStringSlot qOld{ "OldBone" };
	REQUIRE(CachedGetObjectByName(cache, &root, qOld, 1) == child);
	REQUIRE(CachedGetObjectByName(cache, &root, qOld, 1) == child);
	CHECK(cache.GetStats().positiveHits == 1);

	// Simulate hooked destructor invalidating ancestor chain before freeing memory.
	cache.RecordDestructorInvalidation();
	cache.InvalidateChain(reinterpret_cast<std::uintptr_t>(child), GetMockParent);
	root.children.clear();
	child->~MockNode();

	// Reallocate a brand-new MockNode at the EXACT same memory address.
	MockNode* reused = new (storage) MockNode{ "NewBone", &root, {} };
	root.children.push_back(reused);

	CHECK(CachedGetObjectByName(cache, &root, qOld, 1) == nullptr);
	MockStringSlot qNew{ "NewBone" };
	CHECK(CachedGetObjectByName(cache, &root, qNew, 1) == reused);
	CHECK(cache.GetStats().destructorInvalidations == 1);

	reused->~MockNode();
}

TEST_CASE("In-place rename and unhooked detach are caught safely", "[SceneGraphCache]")
{
	NodeGuard::Config cfg{};
	cfg.verifyEveryN = 0;
	cfg.verifyParentChain = true;
	NodeGuard::SceneGraphCache cache{ cfg };

	MockScene scene;
	scene.root = scene.MakeNode("Root");
	MockNode* child = scene.MakeNode("OriginalName", scene.root);

	MockStringSlot q{ "OriginalName" };
	REQUIRE(CachedGetObjectByName(cache, scene.root, q, 1) == child);

	// Unhooked in-place rename.
	child->name = "Renamed";
	CHECK(CachedGetObjectByName(cache, scene.root, q, 1) == nullptr);
	CHECK(cache.GetStats().nameRejects == 1);

	// Restore name and advance past negativeMaxFrameAge (15) so the negative entry from the rename expires cleanly.
	child->name = "OriginalName";
	REQUIRE(CachedGetObjectByName(cache, scene.root, q, 20) == child);
	scene.root->children.clear();
	child->parent = nullptr;

	CHECK(CachedGetObjectByName(cache, scene.root, q, 20) == nullptr);
	CHECK(cache.GetStats().parentRejects == 1);
}

TEST_CASE("Frame TTL expiration including same-frame-only mode (0)", "[SceneGraphCache]")
{
	NodeGuard::Config cfg{};
	cfg.verifyEveryN = 0;
	cfg.positiveMaxFrameAge = 0;  // same-frame only
	cfg.negativeMaxFrameAge = 0;
	NodeGuard::SceneGraphCache cache{ cfg };

	MockScene scene;
	scene.root = scene.MakeNode("Root");
	MockNode* child = scene.MakeNode("Bone", scene.root);
	MockStringSlot qPos{ "Bone" };
	MockStringSlot qNeg{ "Missing" };

	CHECK(CachedGetObjectByName(cache, scene.root, qPos, 10) == child);
	CHECK(CachedGetObjectByName(cache, scene.root, qPos, 10) == child);
	CHECK(cache.GetStats().positiveHits == 1);

	// Advance frame by 1 -> must miss under same-frame-only mode.
	CHECK(CachedGetObjectByName(cache, scene.root, qPos, 11) == child);
	CHECK(cache.GetStats().positiveHits == 1);
	CHECK(cache.GetStats().misses == 2);

	CHECK(CachedGetObjectByName(cache, scene.root, qNeg, 11) == nullptr);
	CHECK(CachedGetObjectByName(cache, scene.root, qNeg, 11) == nullptr);
	CHECK(cache.GetStats().negativeHits == 1);

	CHECK(CachedGetObjectByName(cache, scene.root, qNeg, 12) == nullptr);
	CHECK(cache.GetStats().negativeHits == 1);
	CHECK(cache.GetStats().misses == 4);
}

TEST_CASE("Seqlock rejects caching when a mutation occurs during traversal", "[SceneGraphCache]")
{
	NodeGuard::Config cfg{};
	cfg.verifyEveryN = 0;
	NodeGuard::SceneGraphCache cache{ cfg };

	MockScene scene;
	scene.root = scene.MakeNode("Root");
	MockNode* child = scene.MakeNode("Bone", scene.root);

	const std::uintptr_t rootPtr = reinterpret_cast<std::uintptr_t>(scene.root);
	const std::uintptr_t namePtr = reinterpret_cast<std::uintptr_t>("Bone");
	bool                 mutatedDuringCall = false;

	const std::uintptr_t res = cache.LookupOrCompute(
		rootPtr,
		namePtr,
		1,
		[&](std::uintptr_t r) {
			if (!mutatedDuringCall) {
				mutatedDuringCall = true;
				cache.InvalidateBucket(r);
			}
			return reinterpret_cast<std::uintptr_t>(
				RawGetObjectByName(reinterpret_cast<MockNode*>(r), "Bone"));
		},
		[](std::uintptr_t r) { return EqualsIgnoreCase(reinterpret_cast<const MockNode*>(r)->name, "Bone"); },
		GetMockParent,
		[]() -> std::string_view { return "Bone"; },
		[](std::uintptr_t, std::uintptr_t, std::uintptr_t, std::uint64_t, bool) {});

	CHECK(res == reinterpret_cast<std::uintptr_t>(child));
	CHECK(cache.GetStats().concurrentInsertSkips == 1);

	// Next lookup must miss because the torn traversal was not inserted.
	MockStringSlot q{ "Bone" };
	CHECK(CachedGetObjectByName(cache, scene.root, q, 1) == child);
	CHECK(cache.GetStats().positiveHits == 0);
}

TEST_CASE("Live self-verification detects mismatch and auto-disables", "[SceneGraphCache]")
{
	NodeGuard::Config cfg{};
	cfg.verifyEveryN = 1;
	cfg.verifyParentChain = false;  // Disable parent check so verification itself catches discrepancy.
	cfg.maxMismatchesBeforeDisable = 2;
	NodeGuard::SceneGraphCache cache{ cfg };

	MockScene scene;
	scene.root = scene.MakeNode("Root");
	MockNode* a = scene.MakeNode("Target", scene.root);
	MockNode* b = scene.MakeNode("Other", scene.root);

	std::uint64_t observedCallbacks = 0;
	bool          sawAutoDisable = false;
	auto          onMismatch = [&](std::uintptr_t, std::uintptr_t, std::uintptr_t, std::uint64_t, bool a_disabled) {
        ++observedCallbacks;
        if (a_disabled) {
            sawAutoDisable = true;
        }
	};

	const std::uintptr_t rootPtr = reinterpret_cast<std::uintptr_t>(scene.root);
	const std::uintptr_t namePtr = reinterpret_cast<std::uintptr_t>("Target");

	// Populate cache returning `a`, then force underlying orig to return `b`.
	bool flip = false;
	auto call = [&]() {
		return cache.LookupOrCompute(
			rootPtr,
			namePtr,
			1,
			[&](std::uintptr_t) -> std::uintptr_t {
				return reinterpret_cast<std::uintptr_t>(flip ? b : a);
			},
			[](std::uintptr_t) { return true; },
			GetMockParent,
			[]() -> std::string_view { return "Target"; },
			onMismatch);
	};

	CHECK(call() == reinterpret_cast<std::uintptr_t>(a));
	flip = true;
	CHECK(call() == reinterpret_cast<std::uintptr_t>(b));  // mismatch #1 -> flush + returns actual `b`
	CHECK(cache.GetStats().verifyMismatches == 1);
	CHECK(cache.GetStats().autoDisabled == false);

	// Re-populate with `a`, trigger mismatch #2 -> auto-disable.
	flip = false;
	CHECK(call() == reinterpret_cast<std::uintptr_t>(a));
	flip = true;
	CHECK(call() == reinterpret_cast<std::uintptr_t>(b));
	CHECK(cache.GetStats().verifyMismatches == 2);
	CHECK(cache.GetStats().autoDisabled == true);
	CHECK(sawAutoDisable == true);
	CHECK(observedCallbacks == 2);
}

TEST_CASE("8-thread concurrent stress test yields zero incorrect lookups", "[SceneGraphCache][Stress]")
{
	NodeGuard::Config cfg{};
	cfg.verifyEveryN = 0;
	NodeGuard::SceneGraphCache cache{ cfg };

	// Create 4 actor trees under a shared_mutex so the test harness itself models Skyrim's valid pointer lifetime.
	std::shared_mutex rwLock;
	constexpr int     kTreeCount = 4;
	MockScene         scenes[kTreeCount];
	MockNode*         toggleNodes[kTreeCount]{};
	MockNode*         stableNodes[kTreeCount]{};

	for (int t = 0; t < kTreeCount; ++t) {
		scenes[t].root = scenes[t].MakeNode("ActorRoot_" + std::to_string(t));
		stableNodes[t] = scenes[t].MakeNode("NPC Spine", scenes[t].root);
		toggleNodes[t] = scenes[t].MakeNode("DynamicHelm", scenes[t].root);
	}

	const MockStringSlot qStable{ "NPC Spine" };
	const MockStringSlot qToggle{ "DynamicHelm" };

	std::atomic<std::uint64_t> totalChecks{ 0 };
	std::atomic<std::uint64_t> mismatches{ 0 };
	std::atomic<bool>          stop{ false };
	std::atomic<std::uint32_t> frame{ 1 };

	std::vector<std::thread> readers;
	for (int tid = 0; tid < 7; ++tid) {
		readers.emplace_back([&, tid]() {
			std::mt19937 rng{ static_cast<std::uint32_t>(0xC0FFEE + tid * 17) };
			for (int iter = 0; iter < 30000; ++iter) {
				const int  t = static_cast<int>(rng() % kTreeCount);
				const bool askStable = (rng() % 2) == 0;
				const auto curFrame = frame.load(std::memory_order_relaxed);

				std::shared_lock lock{ rwLock };
				MockNode* expected = RawGetObjectByName(scenes[t].root, askStable ? qStable.text : qToggle.text);
				MockNode* actual = CachedGetObjectByName(cache, scenes[t].root, askStable ? qStable : qToggle, curFrame);
				if (actual != expected) {
					mismatches.fetch_add(1, std::memory_order_relaxed);
				}
				totalChecks.fetch_add(1, std::memory_order_relaxed);
			}
		});
	}

	std::thread writer([&]() {
		bool attached[kTreeCount]{ true, true, true, true };
		int  step = 0;
		while (!stop.load(std::memory_order_relaxed)) {
			const int t = step % kTreeCount;
			{
				std::unique_lock lock{ rwLock };
				if (attached[t]) {
					DetachChildHooked(cache, scenes[t].root, toggleNodes[t]);
					attached[t] = false;
				} else {
					AttachChildHooked(cache, scenes[t].root, toggleNodes[t]);
					attached[t] = true;
				}
				if (step % 17 == 0) {
					cache.InvalidateAll();
				}
				if (step % 5 == 0) {
					frame.fetch_add(1, std::memory_order_relaxed);
				}
			}
			++step;
			std::this_thread::yield();
		}
	});

	for (auto& th : readers) {
		th.join();
	}
	stop.store(true, std::memory_order_relaxed);
	writer.join();

	INFO("Stress checks: " << totalChecks.load() << ", mismatches: " << mismatches.load());
	CHECK(totalChecks.load() == 210000);
	CHECK(mismatches.load() == 0);
}

TEST_CASE("Benchmark: 650-node skeleton+wig tree raw DFS vs NodeGuard", "[Benchmark]")
{
	NodeGuard::Config cfg{};
	cfg.verifyEveryN = 0;
	NodeGuard::SceneGraphCache cache{ cfg };

	MockNode* shallow = nullptr;
	MockNode* deep = nullptr;
	MockScene scene = BuildRealisticCharacterTree(shallow, deep);

	const MockStringSlot qShallow{ shallow->name };
	const MockStringSlot qDeep{ deep->name };
	const MockStringSlot qMissing{ "HDT_NonExistent_Socket" };

	// Warm cache.
	REQUIRE(CachedGetObjectByName(cache, scene.root, qShallow, 1) == shallow);
	REQUIRE(CachedGetObjectByName(cache, scene.root, qDeep, 1) == deep);
	REQUIRE(CachedGetObjectByName(cache, scene.root, qMissing, 1) == nullptr);

	constexpr int            kIters = 100000;
	volatile std::uintptr_t  sink = 0;

	auto measureNsPerOp = [&](auto&& fn) -> double {
		const auto t0 = std::chrono::steady_clock::now();
		for (int i = 0; i < kIters; ++i) {
			sink = reinterpret_cast<std::uintptr_t>(fn());
		}
		const auto t1 = std::chrono::steady_clock::now();
		return std::chrono::duration<double, std::nano>(t1 - t0).count() / static_cast<double>(kIters);
	};

	const double rawShallow = measureNsPerOp([&]() { return RawGetObjectByName(scene.root, qShallow.text); });
	const double cacheShallow = measureNsPerOp([&]() { return CachedGetObjectByNameFast(cache, scene.root, qShallow, 1); });

	const double rawDeep = measureNsPerOp([&]() { return RawGetObjectByName(scene.root, qDeep.text); });
	const double cacheDeep = measureNsPerOp([&]() { return CachedGetObjectByNameFast(cache, scene.root, qDeep, 1); });

	const double rawNeg = measureNsPerOp([&]() { return RawGetObjectByName(scene.root, qMissing.text); });
	const double cacheNeg = measureNsPerOp([&]() { return CachedGetObjectByNameFast(cache, scene.root, qMissing, 1); });

	std::printf("\n[NodeGuard Benchmark — 650-node skeleton + 250-bone wig tree, %d iters]\n", kIters);
	std::printf("  Shallow positive : raw=%8.2f ns | cached=%6.2f ns | speedup=%6.2fx\n", rawShallow, cacheShallow, rawShallow / cacheShallow);
	std::printf("  Deep wig positive: raw=%8.2f ns | cached=%6.2f ns | speedup=%6.2fx\n", rawDeep, cacheDeep, rawDeep / cacheDeep);
	std::printf("  Negative miss    : raw=%8.2f ns | cached=%6.2f ns | speedup=%6.2fx\n", rawNeg, cacheNeg, rawNeg / cacheNeg);
	std::fflush(stdout);

	CHECK(sink == 0);
	CHECK(cacheDeep < rawDeep);
	CHECK(cacheNeg < rawNeg);
}
