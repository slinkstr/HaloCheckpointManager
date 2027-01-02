#include "pch.h"
#include "GetPlayerDatum.h"
#include "MultilevelPointer.h"
#include "PointerDataStore.h"
#include "SettingsStateAndEvents.h"
class SimpleGetPlayerDatum : public GetPlayerDatum::IGetPlayerDatumImpl
{
private:
	static constexpr int kMaxPlayers = 16;

	struct PlayerRecordLayout
	{
		int64_t size;
		int64_t netIdOffset;
		int64_t datumOffset;
	};

	GameState mGame;

	//data
	std::shared_ptr<MultilevelPointer> playerDatumPointer;
	std::optional<PlayerRecordLayout> recordLayout;
	std::shared_ptr<std::atomic<uint64_t>> localPlayerNetId;

	template<typename T>
	static T readFrom(uintptr_t address)
	{
		T value;
		if (!MultilevelPointerSpecialisation::Resolved((void*)address).readData(&value)) { throw HCMRuntimeException(std::format("Failed to read player record: {}", MultilevelPointer::GetLastError())); }
		return value;
	}

	struct Player
	{
		uint64_t netId;
		Datum datum;
	};

	uintptr_t resolveFirstRecord() const
	{
		uintptr_t firstDatumAddress;
		if (!playerDatumPointer->resolve(&firstDatumAddress)) { throw HCMRuntimeException(std::format("Failed to resolve playerDatum: {}", MultilevelPointer::GetLastError())); }
		return firstDatumAddress - recordLayout->datumOffset;
	}

	// The first record always counts as a player, because its network id may be missing in a solo game.
	std::optional<Player> readPlayer(uintptr_t firstRecord, int index) const
	{
		uintptr_t record = firstRecord + index * recordLayout->size;
		uint64_t netId = readFrom<uint64_t>(record + recordLayout->netIdOffset);
		if (index > 0 && netId == 0) { return std::nullopt; }
		return Player{ netId, readFrom<Datum>(record + recordLayout->datumOffset) };
	}

	Datum readFirstPlayerDatum() const
	{
		Datum playerDatum; // inits to null datum
		if (!playerDatumPointer->readData(&playerDatum)) { PLOG_ERROR << "Failed to read playerDatum: " << MultilevelPointer::GetLastError(); }
		return playerDatum;
	}

	Datum findLocalPlayerDatum() const // throws HCMRuntimes
	{
		uint64_t ownNetId = localPlayerNetId->load();
		if (!recordLayout || ownNetId == 0) { return readFirstPlayerDatum(); }

		// Stops at the own record, because trigger checks call this many times per tick.
		uintptr_t firstRecord = resolveFirstRecord();
		bool hasOtherPlayers = false;
		for (int i = 0; i < kMaxPlayers; i++)
		{
			auto player = readPlayer(firstRecord, i);
			if (!player) { continue; }
			if (player->netId == ownNetId) { return player->datum; }
			if (i > 0) { hasOtherPlayers = true; }
		}
		if (hasOtherPlayers) { throw HCMRuntimeException("Could not tell which player is yours"); }
		return readFirstPlayerDatum();
	}

public:
	SimpleGetPlayerDatum(GameState game, IDIContainer& dicon)
		: mGame(game),
		localPlayerNetId(dicon.Resolve<SettingsStateAndEvents>().lock()->localPlayerNetId)
	{
		auto ptr = dicon.Resolve< PointerDataStore>().lock();
		playerDatumPointer = ptr->getData<std::shared_ptr<MultilevelPointer>>("playerDatum", mGame);

		try
		{
			recordLayout =
			{
				.size        = *ptr->getData<std::shared_ptr<int64_t>>("playerRecordSize"       , mGame),
				.netIdOffset = *ptr->getData<std::shared_ptr<int64_t>>("playerRecordNetIdOffset", mGame),
				.datumOffset = *ptr->getData<std::shared_ptr<int64_t>>("playerRecordDatumOffset", mGame),
			};
		}
		catch (HCMInitException& ex)
		{
			PLOG_INFO << "No player record layout for " << mGame.toString() << ": " << ex.what();
		}
	}

	virtual Datum getPlayerDatum() override
	{
		try { return findLocalPlayerDatum(); }
		catch (HCMRuntimeException& ex)
		{
			PLOG_ERROR << "Could not get the local player: " << ex.what();
			return {};
		}
	}

	virtual std::vector<Datum> getAllPlayerDatums() override
	{
		if (!recordLayout) { return { readFirstPlayerDatum() }; }

		std::vector<Datum> datums;
		uintptr_t firstRecord = resolveFirstRecord();
		for (int i = 0; i < kMaxPlayers; i++)
		{
			auto player = readPlayer(firstRecord, i);
			if (player && !player->datum.isNull()) { datums.push_back(player->datum); }
		}
		return datums;
	}
};

GetPlayerDatum::GetPlayerDatum(GameState game, IDIContainer& dicon)
{
	switch (game)
	{
	case GameState::Value::Halo1:
	case GameState::Value::Halo2:
	case GameState::Value::Halo3:
	case GameState::Value::Halo3ODST:
	case GameState::Value::HaloReach:
	case GameState::Value::Halo4:
		pimpl = std::make_unique<SimpleGetPlayerDatum>(game, dicon);
		return;



	default:
		throw HCMInitException("GetPlayerDatum not impl for this game yet");
	}
}

GetPlayerDatum::~GetPlayerDatum() = default;