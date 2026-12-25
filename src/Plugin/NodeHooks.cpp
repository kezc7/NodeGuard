// SPDX-License-Identifier: GPL-3.0-or-later
#include "Plugin/NodeHooks.h"

#include "NodeGuard/SceneGraphCache.h"

namespace NodeGuard::Hooks
{
	namespace
	{
		using DtorFn = void*(RE::NiNode*, std::uint32_t);
		using GetObjectByNameFn = RE::NiAVObject*(RE::NiNode*, const RE::BSFixedString&);
		using AttachChildFn = void(RE::NiNode*, RE::NiAVObject*, bool);
		using InsertChildAtFn = void(RE::NiNode*, std::uint32_t, RE::NiAVObject*);
		using DetachChild1Fn = void(RE::NiNode*, RE::NiAVObject*, RE::NiPointer<RE::NiAVObject>&);
		using DetachChild2Fn = void(RE::NiNode*, RE::NiAVObject*);
		using DetachChildAt1Fn = void(RE::NiNode*, std::uint32_t, RE::NiPointer<RE::NiAVObject>&);
		using DetachChildAt2Fn = void(RE::NiNode*, std::uint32_t);
		using SetAt1Fn = void(RE::NiNode*, std::uint32_t, RE::NiAVObject*, RE::NiPointer<RE::NiAVObject>&);
		using SetAt2Fn = void(RE::NiNode*, std::uint32_t, RE::NiAVObject*);

		constexpr std::size_t kSlotDtor = 0x00;
		constexpr std::size_t kBaseSlotGetObjectByName = 0x2A;
		constexpr std::size_t kBaseSlotAttachChild = 0x35;
		constexpr std::size_t kBaseSlotInsertChildAt = 0x36;
		constexpr std::size_t kBaseSlotDetachChild1 = 0x37;
		constexpr std::size_t kBaseSlotDetachChild2 = 0x38;
		constexpr std::size_t kBaseSlotDetachChildAt1 = 0x39;
		constexpr std::size_t kBaseSlotDetachChildAt2 = 0x3A;
		constexpr std::size_t kBaseSlotSetAt1 = 0x3B;
		constexpr std::size_t kBaseSlotSetAt2 = 0x3C;

		constexpr std::uint32_t kMaxQueuedMismatchLogs = 5;

		SceneGraphCache                         g_cache{};
		Config                                  g_config{};
		std::atomic<bool>                       g_installed{ false };
		std::atomic<bool>                       g_sinksRegistered{ false };
		std::atomic<std::uint32_t>              g_lastPerfCount{ 0 };
		std::atomic<std::uint32_t>              g_frameCounter{ 1 };
		std::atomic<std::uint32_t>              g_queuedMismatchLogs{ 0 };
		std::atomic<std::int64_t>               g_lastStatsLogMs{ 0 };

		std::uintptr_t               g_niNodeOrigGetByName = 0;
		std::array<std::uintptr_t, 8> g_niNodeOrigMutators{};

		[[nodiscard]] std::uintptr_t GetParentPtr(std::uintptr_t a_objPtr) noexcept
		{
			if (a_objPtr == 0) {
				return 0;
			}
			// Verified offset 0x30 on SE, AE, and VR in RE/N/NiAVObject.h.
			return reinterpret_cast<std::uintptr_t>(reinterpret_cast<const RE::NiAVObject*>(a_objPtr)->parent);
		}

		void InvalidateAncestors(RE::NiAVObject* a_obj) noexcept
		{
			if (a_obj) {
				g_cache.InvalidateChain(reinterpret_cast<std::uintptr_t>(a_obj), GetParentPtr);
			}
		}

		[[nodiscard]] std::uint32_t ReadCurrentFrameCounter() noexcept
		{
			const auto* ui = RE::UI::GetSingleton();
			if (!ui) {
				return g_frameCounter.load(std::memory_order_relaxed);
			}

			const std::uint32_t perf = ui->uiTimer.lastPerformanceCount;
			std::uint32_t       prev = g_lastPerfCount.load(std::memory_order_relaxed);
			if (perf != prev && g_lastPerfCount.compare_exchange_strong(prev, perf, std::memory_order_relaxed)) {
				return g_frameCounter.fetch_add(1, std::memory_order_relaxed) + 1;
			}
			return g_frameCounter.load(std::memory_order_relaxed);
		}

		void QueueMismatchLog(
			std::uintptr_t a_root,
			std::uintptr_t a_predicted,
			std::uintptr_t a_actual,
			std::uint64_t  a_mismatchCount,
			bool           a_triggeredAutoDisable) noexcept
		{
			const bool shouldLogDetail =
				g_queuedMismatchLogs.fetch_add(1, std::memory_order_relaxed) < kMaxQueuedMismatchLogs;
			if (!shouldLogDetail && !a_triggeredAutoDisable) {
				return;
			}

			if (auto* tasks = SKSE::GetTaskInterface()) {
				tasks->AddTask([a_root, a_predicted, a_actual, a_mismatchCount, a_triggeredAutoDisable]() {
					if (a_triggeredAutoDisable) {
						logger::error(
							"Self-verification reached {} mismatches (last root=0x{:X}, predicted=0x{:X}, actual=0x{:X}); NodeGuard auto-disabled for this session.",
							a_mismatchCount,
							a_root,
							a_predicted,
							a_actual);
					} else {
						logger::warn(
							"Self-verification mismatch #{} (root=0x{:X}, predicted=0x{:X}, actual=0x{:X}); cache flushed.",
							a_mismatchCount,
							a_root,
							a_predicted,
							a_actual);
					}
				});
			}
		}

		template <std::size_t ClassIdx>
		struct VtableSlotHooks
		{
			inline static DtorFn*            origDtor = nullptr;
			inline static GetObjectByNameFn* origGetObjectByName = nullptr;
			inline static AttachChildFn*     origAttachChild = nullptr;
			inline static InsertChildAtFn*   origInsertChildAt = nullptr;
			inline static DetachChild1Fn*    origDetachChild1 = nullptr;
			inline static DetachChild2Fn*    origDetachChild2 = nullptr;
			inline static DetachChildAt1Fn*  origDetachChildAt1 = nullptr;
			inline static DetachChildAt2Fn*  origDetachChildAt2 = nullptr;
			inline static SetAt1Fn*          origSetAt1 = nullptr;
			inline static SetAt2Fn*          origSetAt2 = nullptr;

			static void* ScalarDeletingDtor(RE::NiNode* a_this, std::uint32_t a_flags)
			{
				g_cache.RecordDestructorInvalidation();
				InvalidateAncestors(a_this);
				return origDtor(a_this, a_flags);
			}

			static RE::NiAVObject* GetObjectByName(RE::NiNode* a_this, const RE::BSFixedString& a_name)
			{
				const std::uintptr_t rootPtr = reinterpret_cast<std::uintptr_t>(a_this);
				const std::uintptr_t namePtr = reinterpret_cast<std::uintptr_t>(a_name.data());
				const std::uint32_t  frame = ReadCurrentFrameCounter();

				const std::uintptr_t result = g_cache.LookupOrCompute(
					rootPtr,
					namePtr,
					frame,
					[&a_name](std::uintptr_t a_root) -> std::uintptr_t {
						return reinterpret_cast<std::uintptr_t>(
							origGetObjectByName(reinterpret_cast<RE::NiNode*>(a_root), a_name));
					},
					[&a_name](std::uintptr_t a_resultPtr) -> bool {
						return reinterpret_cast<const RE::NiAVObject*>(a_resultPtr)->name == a_name;
					},
					GetParentPtr,
					[&a_name]() -> std::string_view {
						return std::string_view{ a_name.c_str(), a_name.size() };
					},
					QueueMismatchLog);

				return reinterpret_cast<RE::NiAVObject*>(result);
			}

			static void AttachChild(RE::NiNode* a_this, RE::NiAVObject* a_child, bool a_firstAvail)
			{
				InvalidateAncestors(a_child);
				InvalidateAncestors(a_this);
				origAttachChild(a_this, a_child, a_firstAvail);
				InvalidateAncestors(a_this);
			}

			static void InsertChildAt(RE::NiNode* a_this, std::uint32_t a_idx, RE::NiAVObject* a_child)
			{
				InvalidateAncestors(a_child);
				InvalidateAncestors(a_this);
				origInsertChildAt(a_this, a_idx, a_child);
				InvalidateAncestors(a_this);
			}

			static void DetachChild1(RE::NiNode* a_this, RE::NiAVObject* a_child, RE::NiPointer<RE::NiAVObject>& a_childOut)
			{
				InvalidateAncestors(a_this);
				origDetachChild1(a_this, a_child, a_childOut);
				InvalidateAncestors(a_this);
			}

			static void DetachChild2(RE::NiNode* a_this, RE::NiAVObject* a_child)
			{
				InvalidateAncestors(a_this);
				origDetachChild2(a_this, a_child);
				InvalidateAncestors(a_this);
			}

			static void DetachChildAt1(RE::NiNode* a_this, std::uint32_t a_idx, RE::NiPointer<RE::NiAVObject>& a_childOut)
			{
				InvalidateAncestors(a_this);
				origDetachChildAt1(a_this, a_idx, a_childOut);
				InvalidateAncestors(a_this);
			}

			static void DetachChildAt2(RE::NiNode* a_this, std::uint32_t a_idx)
			{
				InvalidateAncestors(a_this);
				origDetachChildAt2(a_this, a_idx);
				InvalidateAncestors(a_this);
			}

			static void SetAt1(RE::NiNode* a_this, std::uint32_t a_idx, RE::NiAVObject* a_child, RE::NiPointer<RE::NiAVObject>& a_childOut)
			{
				InvalidateAncestors(a_child);
				InvalidateAncestors(a_this);
				origSetAt1(a_this, a_idx, a_child, a_childOut);
				InvalidateAncestors(a_this);
			}

			static void SetAt2(RE::NiNode* a_this, std::uint32_t a_idx, RE::NiAVObject* a_child)
			{
				InvalidateAncestors(a_child);
				InvalidateAncestors(a_this);
				origSetAt2(a_this, a_idx, a_child);
				InvalidateAncestors(a_this);
			}
		};

		[[nodiscard]] std::uintptr_t ReadVtableSlot(std::uintptr_t a_vtableAddr, std::size_t a_slot) noexcept
		{
			return *reinterpret_cast<const std::uintptr_t*>(a_vtableAddr + (sizeof(void*) * a_slot));
		}

		[[nodiscard]] bool AlreadyPatched(
			const std::array<std::uintptr_t, 32>& a_patched,
			std::size_t                           a_count,
			std::uintptr_t                        a_addr) noexcept
		{
			for (std::size_t i = 0; i < a_count; ++i) {
				if (a_patched[i] == a_addr) {
					return true;
				}
			}
			return false;
		}

		template <std::size_t ClassIdx>
		bool PatchSingleVtable(
			const REL::VariantID&           a_vtableId,
			std::string_view                a_name,
			bool                            a_isExtended,
			std::size_t                     a_vrShift,
			const Config&                   a_config,
			InstallReport&                  a_report,
			std::array<std::uintptr_t, 32>& a_patchedAddrs,
			std::size_t&                    a_patchedCount)
		{
			if (REL::Module::IsVR() && a_vtableId.address() == 0) {
				logger::debug("Skipping {} (unavailable on VR).", a_name);
				return false;
			}

			REL::Relocation<std::uintptr_t> vtbl{ a_vtableId };
			const std::uintptr_t            vtblAddr = vtbl.address();
			if (vtblAddr == 0) {
				logger::warn("Skipping {} (resolved vtable address is null).", a_name);
				return false;
			}

			if (AlreadyPatched(a_patchedAddrs, a_patchedCount, vtblAddr)) {
				logger::debug("Skipping {} (shares already-patched vtable 0x{:X}).", a_name, vtblAddr);
				return false;
			}

			const std::size_t slotGetByName = kBaseSlotGetObjectByName + a_vrShift;
			const std::size_t slotAttachChild = kBaseSlotAttachChild + a_vrShift;
			const std::size_t slotInsertChildAt = kBaseSlotInsertChildAt + a_vrShift;
			const std::size_t slotDetachChild1 = kBaseSlotDetachChild1 + a_vrShift;
			const std::size_t slotDetachChild2 = kBaseSlotDetachChild2 + a_vrShift;
			const std::size_t slotDetachChildAt1 = kBaseSlotDetachChildAt1 + a_vrShift;
			const std::size_t slotDetachChildAt2 = kBaseSlotDetachChildAt2 + a_vrShift;
			const std::size_t slotSetAt1 = kBaseSlotSetAt1 + a_vrShift;
			const std::size_t slotSetAt2 = kBaseSlotSetAt2 + a_vrShift;

			const std::uintptr_t curDtor = ReadVtableSlot(vtblAddr, kSlotDtor);
			const std::uintptr_t curGetByName = ReadVtableSlot(vtblAddr, slotGetByName);
			const std::array<std::uintptr_t, 8> curMutators{
				ReadVtableSlot(vtblAddr, slotAttachChild),
				ReadVtableSlot(vtblAddr, slotInsertChildAt),
				ReadVtableSlot(vtblAddr, slotDetachChild1),
				ReadVtableSlot(vtblAddr, slotDetachChild2),
				ReadVtableSlot(vtblAddr, slotDetachChildAt1),
				ReadVtableSlot(vtblAddr, slotDetachChildAt2),
				ReadVtableSlot(vtblAddr, slotSetAt1),
				ReadVtableSlot(vtblAddr, slotSetAt2)
			};

			if (ClassIdx == 0) {
				g_niNodeOrigGetByName = curGetByName;
				g_niNodeOrigMutators = curMutators;
			} else if (a_isExtended) {
				std::size_t matchingMutators = 0;
				for (std::size_t i = 0; i < curMutators.size(); ++i) {
					if (curMutators[i] != 0 && curMutators[i] == g_niNodeOrigMutators[i]) {
						++matchingMutators;
					}
				}
				if (matchingMutators < 4) {
					logger::warn(
						"Skipping extended subclass {} (only {}/8 mutator slots match NiNode layout).",
						a_name,
						matchingMutators);
					return false;
				}
			}

			using Hooks = VtableSlotHooks<ClassIdx>;
			Hooks::origDtor = reinterpret_cast<DtorFn*>(curDtor);
			Hooks::origGetObjectByName = reinterpret_cast<GetObjectByNameFn*>(curGetByName);
			Hooks::origAttachChild = reinterpret_cast<AttachChildFn*>(curMutators[0]);
			Hooks::origInsertChildAt = reinterpret_cast<InsertChildAtFn*>(curMutators[1]);
			Hooks::origDetachChild1 = reinterpret_cast<DetachChild1Fn*>(curMutators[2]);
			Hooks::origDetachChild2 = reinterpret_cast<DetachChild2Fn*>(curMutators[3]);
			Hooks::origDetachChildAt1 = reinterpret_cast<DetachChildAt1Fn*>(curMutators[4]);
			Hooks::origDetachChildAt2 = reinterpret_cast<DetachChildAt2Fn*>(curMutators[5]);
			Hooks::origSetAt1 = reinterpret_cast<SetAt1Fn*>(curMutators[6]);
			Hooks::origSetAt2 = reinterpret_cast<SetAt2Fn*>(curMutators[7]);

			std::atomic_thread_fence(std::memory_order_release);

			std::size_t slotsHere = 0;
			const bool  patchGetByName =
				curGetByName != 0 && (!a_isExtended || curGetByName == g_niNodeOrigGetByName);

			if (a_config.hookDestructors && curDtor != 0) {
				(void)vtbl.write_vfunc(kSlotDtor, &Hooks::ScalarDeletingDtor);
				++a_report.destructorSlotsPatched;
				++slotsHere;
			}

			if (patchGetByName) {
				(void)vtbl.write_vfunc(slotGetByName, &Hooks::GetObjectByName);
				++a_report.getObjectByNameSlotsPatched;
				++slotsHere;
			}

			auto patchMutator = [&](std::size_t a_slot, std::uintptr_t a_orig, auto a_thunk) {
				if (a_orig == 0) {
					return;
				}
				if (a_isExtended && a_orig != g_niNodeOrigMutators[a_slot - slotAttachChild]) {
					return;
				}
				(void)vtbl.write_vfunc(a_slot, a_thunk);
				++a_report.mutatorSlotsPatched;
				++slotsHere;
			};

			patchMutator(slotAttachChild, curMutators[0], &Hooks::AttachChild);
			patchMutator(slotInsertChildAt, curMutators[1], &Hooks::InsertChildAt);
			patchMutator(slotDetachChild1, curMutators[2], &Hooks::DetachChild1);
			patchMutator(slotDetachChild2, curMutators[3], &Hooks::DetachChild2);
			patchMutator(slotDetachChildAt1, curMutators[4], &Hooks::DetachChildAt1);
			patchMutator(slotDetachChildAt2, curMutators[5], &Hooks::DetachChildAt2);
			patchMutator(slotSetAt1, curMutators[6], &Hooks::SetAt1);
			patchMutator(slotSetAt2, curMutators[7], &Hooks::SetAt2);

			if (slotsHere > 0) {
				if (a_patchedCount < a_patchedAddrs.size()) {
					a_patchedAddrs[a_patchedCount++] = vtblAddr;
				}
				if (a_isExtended) {
					++a_report.extendedVtablesPatched;
				} else {
					++a_report.coreVtablesPatched;
				}
				a_report.totalSlotsPatched += slotsHere;
				logger::debug(
					"Patched {} ({} vtable 0x{:X}): {} slots (GetObjectByName={}).",
					a_name,
					a_isExtended ? "extended" : "core",
					vtblAddr,
					slotsHere,
					patchGetByName ? "yes" : "no");
				return true;
			}

			return false;
		}

		class EventSink final :
			public RE::BSTEventSink<RE::TESObjectLoadedEvent>,
			public RE::BSTEventSink<RE::TESCellAttachDetachEvent>,
			public RE::BSTEventSink<RE::TESFormDeleteEvent>,
			public RE::BSTEventSink<RE::TESResetEvent>,
			public RE::BSTEventSink<RE::TESSwitchRaceCompleteEvent>,
			public RE::BSTEventSink<RE::MenuOpenCloseEvent>
		{
		public:
			static EventSink* GetSingleton()
			{
				static EventSink singleton;
				return &singleton;
			}

			RE::BSEventNotifyControl ProcessEvent(
				const RE::TESObjectLoadedEvent* a_event,
				RE::BSTEventSource<RE::TESObjectLoadedEvent>*) override
			{
				if (a_event && !a_event->loaded) {
					g_cache.InvalidateAll();
				}
				return RE::BSEventNotifyControl::kContinue;
			}

			RE::BSEventNotifyControl ProcessEvent(
				const RE::TESCellAttachDetachEvent* a_event,
				RE::BSTEventSource<RE::TESCellAttachDetachEvent>*) override
			{
				if (a_event && !a_event->attached) {
					g_cache.InvalidateAll();
				}
				return RE::BSEventNotifyControl::kContinue;
			}

			RE::BSEventNotifyControl ProcessEvent(
				const RE::TESFormDeleteEvent*,
				RE::BSTEventSource<RE::TESFormDeleteEvent>*) override
			{
				g_cache.InvalidateAll();
				return RE::BSEventNotifyControl::kContinue;
			}

			RE::BSEventNotifyControl ProcessEvent(
				const RE::TESResetEvent*,
				RE::BSTEventSource<RE::TESResetEvent>*) override
			{
				g_cache.InvalidateAll();
				return RE::BSEventNotifyControl::kContinue;
			}

			RE::BSEventNotifyControl ProcessEvent(
				const RE::TESSwitchRaceCompleteEvent*,
				RE::BSTEventSource<RE::TESSwitchRaceCompleteEvent>*) override
			{
				g_cache.InvalidateAll();
				return RE::BSEventNotifyControl::kContinue;
			}

			RE::BSEventNotifyControl ProcessEvent(
				const RE::MenuOpenCloseEvent* a_event,
				RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override
			{
				if (a_event) {
					const std::string_view menu = a_event->menuName.c_str();
					if (menu == "RaceSex Menu"sv || menu == "Loading Menu"sv || menu == "Main Menu"sv) {
						g_cache.InvalidateAll();
					}
				}
				MaybeLogPeriodicStats();
				return RE::BSEventNotifyControl::kContinue;
			}
		};

		[[nodiscard]] std::int64_t NowMs() noexcept
		{
			return std::chrono::duration_cast<std::chrono::milliseconds>(
					   std::chrono::steady_clock::now().time_since_epoch())
			    .count();
		}
	}

	InstallReport Install(const Config& a_config)
	{
		InstallReport report{};
		g_config = a_config;
		g_cache.Configure(a_config);

		if (g_installed.exchange(true, std::memory_order_acq_rel)) {
			report.installed = true;
			return report;
		}

		if (!a_config.enabled) {
			logger::info("NodeGuard disabled by configuration (bEnabled=false); no vtable hooks installed.");
			return report;
		}

		const bool        isVR = REL::Module::IsVR();
		const std::size_t vrShift = isVR ? 1u : 0u;
		report.isVR = isVR;
		report.vrSlotShift = vrShift;

		std::array<std::uintptr_t, 32> patchedAddrs{};
		std::size_t                    patchedCount = 0;

		// 12 core header-verified NiNode family vtables.
		PatchSingleVtable<0>(RE::VTABLE_NiNode[0], "NiNode"sv, false, vrShift, a_config, report, patchedAddrs, patchedCount);
		PatchSingleVtable<1>(RE::VTABLE_BSNiNode[0], "BSNiNode"sv, false, vrShift, a_config, report, patchedAddrs, patchedCount);
		PatchSingleVtable<2>(RE::VTABLE_BSFadeNode[0], "BSFadeNode"sv, false, vrShift, a_config, report, patchedAddrs, patchedCount);
		PatchSingleVtable<3>(RE::VTABLE_BSFaceGenNiNode[0], "BSFaceGenNiNode"sv, false, vrShift, a_config, report, patchedAddrs, patchedCount);
		PatchSingleVtable<4>(RE::VTABLE_BSMultiBoundNode[0], "BSMultiBoundNode"sv, false, vrShift, a_config, report, patchedAddrs, patchedCount);
		PatchSingleVtable<5>(RE::VTABLE_BSOrderedNode[0], "BSOrderedNode"sv, false, vrShift, a_config, report, patchedAddrs, patchedCount);
		PatchSingleVtable<6>(RE::VTABLE_BSValueNode[0], "BSValueNode"sv, false, vrShift, a_config, report, patchedAddrs, patchedCount);
		PatchSingleVtable<7>(RE::VTABLE_ShadowSceneNode[0], "ShadowSceneNode"sv, false, vrShift, a_config, report, patchedAddrs, patchedCount);
		PatchSingleVtable<8>(RE::VTABLE_BGSDecalNode[0], "BGSDecalNode"sv, false, vrShift, a_config, report, patchedAddrs, patchedCount);
		PatchSingleVtable<9>(RE::VTABLE_BSMasterParticleSystem[0], "BSMasterParticleSystem"sv, false, vrShift, a_config, report, patchedAddrs, patchedCount);
		PatchSingleVtable<10>(RE::VTABLE_BSSceneGraph[0], "BSSceneGraph"sv, false, vrShift, a_config, report, patchedAddrs, patchedCount);
		PatchSingleVtable<11>(RE::VTABLE_SceneGraph[0], "SceneGraph"sv, false, vrShift, a_config, report, patchedAddrs, patchedCount);

		// 10 extended NiNode-family vtables (gated by bHookExtendedSubclasses + runtime slot verification).
		if (a_config.hookExtendedSubclasses && g_niNodeOrigGetByName != 0) {
			PatchSingleVtable<12>(RE::VTABLE_BSLeafAnimNode[0], "BSLeafAnimNode"sv, true, vrShift, a_config, report, patchedAddrs, patchedCount);
			PatchSingleVtable<13>(RE::VTABLE_BSTreeNode[0], "BSTreeNode"sv, true, vrShift, a_config, report, patchedAddrs, patchedCount);
			PatchSingleVtable<14>(RE::VTABLE_NiBillboardNode[0], "NiBillboardNode"sv, true, vrShift, a_config, report, patchedAddrs, patchedCount);
			PatchSingleVtable<15>(RE::VTABLE_NiSwitchNode[0], "NiSwitchNode"sv, true, vrShift, a_config, report, patchedAddrs, patchedCount);
			PatchSingleVtable<16>(RE::VTABLE_BSRangeNode[0], "BSRangeNode"sv, true, vrShift, a_config, report, patchedAddrs, patchedCount);
			PatchSingleVtable<17>(RE::VTABLE_BSTempNode[0], "BSTempNode"sv, true, vrShift, a_config, report, patchedAddrs, patchedCount);
			PatchSingleVtable<18>(RE::VTABLE_BSBlastNode[0], "BSBlastNode"sv, true, vrShift, a_config, report, patchedAddrs, patchedCount);
			PatchSingleVtable<19>(RE::VTABLE_BSDebrisNode[0], "BSDebrisNode"sv, true, vrShift, a_config, report, patchedAddrs, patchedCount);
			PatchSingleVtable<20>(RE::VTABLE_BSPortalSharedNode[0], "BSPortalSharedNode"sv, true, vrShift, a_config, report, patchedAddrs, patchedCount);
			PatchSingleVtable<21>(RE::VTABLE_BSClearZNode[0], "BSClearZNode"sv, true, vrShift, a_config, report, patchedAddrs, patchedCount);
		}

		report.installed = report.totalSlotsPatched > 0;
		g_lastStatsLogMs.store(NowMs(), std::memory_order_relaxed);
		return report;
	}

	void RegisterEventSinks()
	{
		if (!g_config.enabled || g_sinksRegistered.exchange(true, std::memory_order_acq_rel)) {
			return;
		}

		auto* sink = EventSink::GetSingleton();
		if (auto* holder = RE::ScriptEventSourceHolder::GetSingleton()) {
			holder->AddEventSink<RE::TESObjectLoadedEvent>(sink);
			holder->AddEventSink<RE::TESCellAttachDetachEvent>(sink);
			holder->AddEventSink<RE::TESFormDeleteEvent>(sink);
			holder->AddEventSink<RE::TESResetEvent>(sink);
			holder->AddEventSink<RE::TESSwitchRaceCompleteEvent>(sink);
			logger::info("Registered ScriptEventSourceHolder invalidation sinks (5 events).");
		} else {
			logger::warn("ScriptEventSourceHolder unavailable; unload event sinks not registered.");
		}

		if (auto* ui = RE::UI::GetSingleton()) {
			ui->AddEventSink<RE::MenuOpenCloseEvent>(sink);
			logger::info("Registered UI MenuOpenCloseEvent sink.");
		} else {
			logger::warn("UI singleton unavailable; MenuOpenCloseEvent sink not registered.");
		}
	}

	void InvalidateAll(std::string_view a_reason)
	{
		g_cache.InvalidateAll();
		logger::debug("Global cache invalidation ({}).", a_reason);
	}

	StatsSnapshot GetStats()
	{
		return g_cache.GetStats();
	}

	void LogStats(std::string_view a_reason)
	{
		const auto s = g_cache.GetStats();
		logger::info(
			"[Stats: {}] lookups={} posHits={} negHits={} misses={} hitRate={:.2f}% recBypass={} parentRej={} nameRej={} negHashRej={} seqSkip={} bucketInv={} globalInv={} dtorInv={} verifyChecks={} verifyMismatch={} autoDisabled={}",
			a_reason,
			s.totalLookups,
			s.positiveHits,
			s.negativeHits,
			s.misses,
			s.HitRatePercent(),
			s.recursiveBypassed,
			s.parentRejects,
			s.nameRejects,
			s.negativeHashRejects,
			s.concurrentInsertSkips,
			s.bucketInvalidations,
			s.globalInvalidations,
			s.destructorInvalidations,
			s.verifyChecks,
			s.verifyMismatches,
			s.autoDisabled ? "true" : "false");
		g_lastStatsLogMs.store(NowMs(), std::memory_order_relaxed);
	}

	void MaybeLogPeriodicStats()
	{
		if (g_config.statsLogIntervalSeconds == 0) {
			return;
		}
		const std::int64_t now = NowMs();
		std::int64_t       last = g_lastStatsLogMs.load(std::memory_order_relaxed);
		const std::int64_t intervalMs = static_cast<std::int64_t>(g_config.statsLogIntervalSeconds) * 1000;
		if ((now - last) >= intervalMs &&
		    g_lastStatsLogMs.compare_exchange_strong(last, now, std::memory_order_relaxed)) {
			LogStats("periodic");
		}
	}
}
