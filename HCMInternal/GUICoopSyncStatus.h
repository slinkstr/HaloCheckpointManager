#pragma once
#include "IGUIElement.h"
#include "CoopSyncStatus.h"

class GUICoopSyncStatus : public IGUIElement {

private:
	std::weak_ptr<SharedCoopSyncStatus> mStatusWeak;

	static void renderPlayers(const std::vector<CoopSyncPlayer>& players)
	{
		if (players.empty()) { return; }
		if (!ImGui::BeginTable("##coopSyncPlayers", 3, ImGuiTableFlags_Borders | ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_NoHostExtendX)) { return; }

		ImGui::TableSetupColumn("Player");
		ImGui::TableSetupColumn("Status");
		ImGui::TableSetupColumn("Round trip");
		ImGui::TableHeadersRow();
		for (const auto& player : players)
		{
			ImGui::TableNextColumn();
			ImGui::TextUnformatted(player.name.c_str());
			ImGui::TableNextColumn();
			ImGui::TextUnformatted(player.status.c_str());
			ImGui::TableNextColumn();
			ImGui::TextUnformatted(player.roundTripMs ? std::format("{} ms", *player.roundTripMs).c_str() : "-");
		}
		ImGui::EndTable();
	}

public:
	GUICoopSyncStatus(GameState implGame, ToolTipCollection tooltip, std::shared_ptr<SharedCoopSyncStatus> status)
		: IGUIElement(implGame, std::nullopt, tooltip), mStatusWeak(status)
	{
		this->currentHeight = GUIFrameHeightWithSpacing;
	}

	void render(HotkeyRenderer& hotkeyRenderer) override
	{
		auto sharedStatus = mStatusWeak.lock();
		if (!sharedStatus)
		{
			PLOG_ERROR << "bad mStatus weakptr when rendering " << getName();
			return;
		}

		CoopSyncStatus status = sharedStatus->get();
		float startY = ImGui::GetCursorPosY();
		ImGui::BeginGroup();
		ImGui::TextWrapped("%s", status.summary.c_str());
		if (!status.delay.empty()) { ImGui::TextWrapped("%s", status.delay.c_str()); }
		renderPlayers(status.players);
		ImGui::EndGroup();
		renderTooltip();
		currentHeight = ImGui::GetCursorPosY() - startY;
		DEBUG_GUI_HEIGHT;
	}

	std::string_view getName() override { return "Co-op sync status"; }

};
