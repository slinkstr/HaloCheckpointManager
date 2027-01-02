#pragma once
#include "IOptionalCheat.h"
#include "GameState.h"
#include "DIContainer.h"
#include "MultilevelPointer.h"
#include "InjectRequirements.h"
#include "PointerDataStore.h"
#include "ISharedMemory.h"
#include "IMCCStateHook.h"
#include "GetMCCVersion.h"
#include "IMessagesGUI.h"
#include "SettingsStateAndEvents.h"
#include "RuntimeExceptionHandler.h"
#include "ModalDialogRenderer.h"
#include "IMakeOrGetCheat.h"
#include "GameTickEventHook.h"
#include "CoopCheckpoint.h"


class DumpCheckpoint : public IOptionalCheat {
private:
	static constexpr uint32_t kMaxForcedCheckpointTicks = 60;
	static constexpr DWORD    kForcedCheckpointWaitMs   = 100; // for MCC versions without tick hook data, a tick takes up to 33 ms

	struct Dump
	{
		std::string checkpointName;
		SelectedFolderData folder;
		std::optional<std::string> coopId;
	};

	struct PendingDump
	{
		Dump dump;
		std::vector<byte> previousCheckpoint;
		uint32_t startTick;
	};

	// which game is this implementation for
	GameState mImplGame;

	// injected services
	std::weak_ptr<IMCCStateHook> mccStateHookWeak;
	std::weak_ptr<IMessagesGUI> messagesGUIWeak;
	std::shared_ptr<RuntimeExceptionHandler> runtimeExceptions;
	std::weak_ptr<IGetMCCVersion> getMCCVerWeak;
	std::weak_ptr<ISharedMemory> sharedMemWeak;
	std::weak_ptr<ModalDialogRenderer> modalDialogsWeak;
	std::weak_ptr<SettingsStateAndEvents> settingsWeak;
	std::optional<std::weak_ptr<GameTickEventHook>> gameTickEventHookOptionalWeak;


	// data
	std::shared_ptr<InjectRequirements> mInjectRequirements;
	std::shared_ptr<MultilevelPointer> mCheckpointLocation1;
	std::shared_ptr<MultilevelPointer> mCheckpointLocation2;
	std::shared_ptr<MultilevelPointer> mDoubleRevertFlag;
	std::shared_ptr<int64_t> mCheckpointLength;

	std::mutex pendingDumpMutex;
	std::optional<PendingDump> pendingDump;
	std::jthread writeThread; // only used with pendingDumpMutex locked

	// event callbacks, destroyed first because they use everything above
	std::unique_ptr<ScopedCallback<GameTickEvent>> gameTickCallback;
	std::unique_ptr<ScopedCallback<SyncedCommandEvent>> syncedCommandCallback;
	std::unique_ptr<ScopedCallback<ActionEvent>> dumpCheckpointCallback;


	// primary event callback
	void onDump() {


		try
		{
			lockOrThrow(mccStateHookWeak, mccStateHook);
			lockOrThrow(sharedMemWeak, sharedMem);
			lockOrThrow(modalDialogsWeak, modalDialogs);
			lockOrThrow(settingsWeak, settings);


			if (!mccStateHook->isGameCurrentlyPlaying(mImplGame)) return;
			PLOG_DEBUG << "onDump called " << mImplGame.toString();

			SYSTEMTIME time;
			GetSystemTime(&time);

			if (*settings->isInCoop)
			{
				CoopCheckpoint::DumpCommand command{ CoopCheckpoint::makeId(), time, settings->dumpCheckpointForcesSave->GetValue() };
				settings->syncedCommandRequestEvent->operator()(mImplGame, command.toSyncedCommand());
				return;
			}

			// generate a default checkpoint name
			std::string checkpointName = makeCheckpointName(time);

			// ask the user what they want to call it, if they want that. Otherwise we use the default checkpoint name
			if (settings->autonameCheckpoints->GetValue() == false)
			{
				PLOG_DEBUG << "calling blocking func showSaveDumpNameDialog";
				auto modalReturn = modalDialogs->showReturningDialog((ModalDialogFactory::makeCheckpointDumpNameDialog("Name dumped checkpoint", checkpointName))); // this is a blocking call
				PLOG_DEBUG << "showSaveDumpNameDialog returned! ";

				if (!std::get<bool>(modalReturn)) { PLOG_DEBUG << "User cancelled dump"; return; } // user cancelled dump
				checkpointName = std::get<std::string>(modalReturn); // get the name the user set
			}

			startDump({ checkpointName, sharedMem->getDumpInfo(mImplGame) }, settings->dumpCheckpointForcesSave->GetValue());
		}
		catch (HCMRuntimeException ex)
		{
			runtimeExceptions->handleMessage(ex);
		}
	}

	void onSyncedCommand(GameState game, const SyncedCommand& syncedCommand, bool& isHandled) // throws HCMRuntimes
	{
		if (game != mImplGame || syncedCommand.type != SyncedCommandType::dumpCheckpoint) { return; }
		isHandled = true;

		auto command = CoopCheckpoint::DumpCommand::fromSyncedCommand(syncedCommand);
		if (!command) { throw HCMRuntimeException("Bad dump command"); }
		lockOrThrow(sharedMemWeak, sharedMem);
		startDump({ makeCheckpointName(command->time) + "_coop", sharedMem->getDumpInfo(mImplGame), command->id }, command->forcesCheckpoint);
	}

	void startDump(const Dump& dump, bool forcesCheckpoint) // throws HCMRuntimes
	{
		std::lock_guard<std::mutex> lock(pendingDumpMutex);
		if (!forcesCheckpoint)
		{
			startWriting(readCheckpoint(), dump);
			return;
		}
		if (pendingDump) { throw HCMRuntimeException("The previous dump is still waiting for its checkpoint"); }
		lockOrThrow(settingsWeak, settings);

		if (!gameTickEventHookOptionalWeak)
		{
			settings->forceCheckpointEvent->operator()();
			Sleep(kForcedCheckpointWaitMs);
			startWriting(readCheckpoint(), dump);
			return;
		}
		lockOrThrow(gameTickEventHookOptionalWeak.value(), gameTickEventHook);

		pendingDump      =PendingDump{ dump, readCheckpoint(), gameTickEventHook->getCurrentGameTick() };
		gameTickCallback = gameTickEventHook->getGameTickEvent()->subscribe([this](uint32_t tick) { onGameTick(tick); });
		settings->forceCheckpointEvent->operator()();
	}

	// Forcing a checkpoint only sets a flag, the game makes the checkpoint later.
	void onGameTick(uint32_t tick)
	{
		std::lock_guard<std::mutex> lock(pendingDumpMutex);
		if (!pendingDump) { return; }

		try
		{
			if (tick < pendingDump->startTick) { throw HCMRuntimeException("Dump cancelled, the game went back before its checkpoint was made"); }

			auto checkpointData = readCheckpoint();
			if (checkpointData == pendingDump->previousCheckpoint)
			{
				if (tick <= pendingDump->startTick + kMaxForcedCheckpointTicks) { return; }
				throw HCMRuntimeException("Dump cancelled, the game did not make the forced checkpoint");
			}

			PLOG_INFO << std::format("forced checkpoint of tick {} was ready at tick {}", pendingDump->startTick, tick);
			startWriting(std::move(checkpointData), pendingDump->dump);
		}
		catch (HCMRuntimeException ex)
		{
			runtimeExceptions->handleMessage(ex);
		}
		pendingDump.reset();
		gameTickCallback.reset();
	}

	static std::string makeCheckpointName(const SYSTEMTIME& t)
	{
		return std::format(
			"Checkpoint_{:04}{:02}{:02}_{:02}{:02}{:02}",
			t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
	}

	std::vector<byte> readCheckpoint() const
	{
		auto checkpointLocation = mCheckpointLocation1;
		if (!mInjectRequirements->singleCheckpoint)
		{
			bool firstCheckpoint;
			if (!mDoubleRevertFlag->readData(&firstCheckpoint)) { throw HCMRuntimeException(std::format("Could not read which checkpoint is the last one: {}", MultilevelPointer::GetLastError())); }
			checkpointLocation = firstCheckpoint ? mCheckpointLocation1 : mCheckpointLocation2;
		}

		std::vector<byte> checkpointData(*mCheckpointLength);
		if (!checkpointLocation->readArrayData(checkpointData.data(), checkpointData.size())) { throw HCMRuntimeException(std::format("Could not read the checkpoint: {}", MultilevelPointer::GetLastError())); }
		return checkpointData;
	}

	void startWriting(std::vector<byte> checkpointData, const Dump& dump)
	{
		writeThread = std::jthread([this, checkpointData = std::move(checkpointData), dump]() mutable
			{
				try
				{
					saveCheckpoint(std::move(checkpointData), dump);
				}
				catch (HCMRuntimeException ex)
				{
					runtimeExceptions->handleMessage(ex);
				}
			});
	}

	void saveCheckpoint(std::vector<byte> checkpointData, Dump dump)
	{
		lockOrThrow(messagesGUIWeak, messagesGUI);
		lockOrThrow(getMCCVerWeak, getMCCVer);

		if (dump.coopId && !CoopCheckpoint::tryWriteId(checkpointData, *dump.coopId))
		{
			messagesGUI->addMessage("No space for the co-op id in this checkpoint, it cannot be injected in co-op.");
		}

		// add version information to last 10 bytes of file
		std::string versionString = getMCCVer->getMCCVersionAsString().data();
		if (versionString.size() != 10) throw HCMRuntimeException(std::format("Version string was the wrong size somehow?! Expected: 10, Actual: {}", versionString.size()));
		std::copy(std::begin(versionString), std::end(versionString), std::end(checkpointData) - 10);

		auto makePath = [&](const std::string& name) { return dump.folder.selectedFolderPath + "\\" + name + ".bin"; };
		if (dump.coopId)
		{
			std::string baseName = dump.checkpointName;
			for (int i = 2; fileExists(makePath(dump.checkpointName)); i++) { dump.checkpointName = std::format("{}_{}", baseName, i); }
		}

		auto dumpPath = makePath(dump.checkpointName);
		PLOG_DEBUG << "dump path: " << dumpPath;

		// Check if file already exists
		if (fileExists(dumpPath))
			throw HCMRuntimeException("File already exists at path: " + dumpPath);

		// setup file stream and write
		std::ofstream dumpFile(str_to_wstr(dumpPath), std::ios::binary); // convert to wstr to handle unicode characters
		if (!dumpFile) throw HCMRuntimeException(std::format("Could not create file at location: {},\nare there naughty characters in your checkpoint name?", dumpPath));

		dumpFile.write((char*)checkpointData.data(), checkpointData.size());
		dumpFile.close();
		if (!dumpFile) throw HCMRuntimeException(std::format("Failed to write checkpoint file to location {}", dumpPath));

		messagesGUI->addMessage(std::format("Dumped checkpoint: {}.bin to {}", dump.checkpointName, dump.folder.selectedFolderName));

		PLOG_INFO << std::format("successfully dumped checkpoint to path: {}, co-op id: {}", dumpPath, dump.coopId.value_or("none"));
	}


public:
	DumpCheckpoint(GameState game, IDIContainer& dicon)
		: mImplGame(game),
		mccStateHookWeak(dicon.Resolve<IMCCStateHook>()),
		messagesGUIWeak(dicon.Resolve<IMessagesGUI>()),
		runtimeExceptions(dicon.Resolve<RuntimeExceptionHandler>()),
		getMCCVerWeak(dicon.Resolve<IGetMCCVersion>()),
		sharedMemWeak(dicon.Resolve<ISharedMemory>()),
		modalDialogsWeak(dicon.Resolve<ModalDialogRenderer>()),
		settingsWeak(dicon.Resolve<SettingsStateAndEvents>())
	{
		auto ptr = dicon.Resolve<PointerDataStore>().lock();
		mInjectRequirements = ptr->getData<std::shared_ptr<InjectRequirements>>("injectRequirements", game);
		mCheckpointLength = ptr->getData< std::shared_ptr<int64_t>>("checkpointLength", game);
		mCheckpointLocation1 = ptr->getData< std::shared_ptr<MultilevelPointer>>("checkpointLocation1", game);

		if (!mInjectRequirements->singleCheckpoint)
		{
			mCheckpointLocation2 = ptr->getData< std::shared_ptr<MultilevelPointer>>("checkpointLocation2", game);
			mDoubleRevertFlag = ptr->getData< std::shared_ptr<MultilevelPointer>>("doubleRevertFlag", game);
		}

		try
		{
			gameTickEventHookOptionalWeak = resolveDependentCheat(GameTickEventHook);
		}
		catch (HCMInitException ex)
		{
			PLOG_ERROR << "Dump checkpoint couldn't acquire GameTickEventHook service: " << ex.what();
		}

		auto settings = dicon.Resolve<SettingsStateAndEvents>().lock();
		syncedCommandCallback  = std::make_unique<ScopedCallback<SyncedCommandEvent>>(settings->syncedCommandEvent , [this](GameState g, const SyncedCommand& command, bool& isHandled) { onSyncedCommand(g, command, isHandled); });
		dumpCheckpointCallback = std::make_unique<ScopedCallback<ActionEvent>>       (settings->dumpCheckpointEvent, [this]() { onDump(); });
	}

	~DumpCheckpoint()
	{
		PLOG_VERBOSE << "~" << getName();
	}


	std::string_view getName() override { return nameof(DumpCheckpoint); }
};
