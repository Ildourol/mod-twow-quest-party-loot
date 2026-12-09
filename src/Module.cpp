// SPDX-License-Identifier: AGPL-3.0-only

namespace QuestPartyLoot
{
    namespace Config
    {
        void AddConfigScripts();
    }

    namespace Prd
    {
        void AddPrdScripts();
    }
}

void AddQuestPartyLootGenerationScripts();
void AddQuestPartyLootCommandScripts();

void Addmod_twow_quest_party_lootScripts()
{
    QuestPartyLoot::Config::AddConfigScripts();
    QuestPartyLoot::Prd::AddPrdScripts();
    AddQuestPartyLootGenerationScripts();
    AddQuestPartyLootCommandScripts();
}
