#pragma once


// memory management for skill upgrades, persisted across sessions. Access must be synchronized with g_progressMutex.
void ProcessPendingSkillUpgrades();
