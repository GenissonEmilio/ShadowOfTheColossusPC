# Campaign achievements

The standalone desktop launcher's **Achievements** page shows earned badges and dates from the current player profile. The game plays a chime and draws a badge when it saves a new unlock. Local progress works offline and is stored in `player/achievements.tsv` on desktop. Rarity in the standalone launcher is a difficulty label. RecompLauncher can show player unlock rates after its catalog has aggregate data.

The first catalog covers each of the 16 story victories and the campaign ending on SCUS-97472 USA and SCES-53326 PAL v1.00. The game checks the committed victory or ending event. Demo play, Time Attack and Reminiscence do not unlock story badges. Using the port's assists or restoring a save state marks the RecompLauncher session casual.

## RecompLauncher

Generate the JSON for the existing `shadowofthecolossuspc` entry with the command below.

```sh
python tools/achievements/export_recomp_achievements.py --output recomp-achievements.json
```

The source catalog is `game/achievements/catalog.tsv`. The exporter uses stable event IDs, English and Brazilian Portuguese text and HTTPS links to the original badge icons. The import belongs in the developer hub's **Achievements** panel. Keep the hosted entry offline while testing and review it with a build that sends those events before making it live. The game's only connection is to the local session provided by RecompLauncher. The launcher owns account sign-in, online sync and ranking.

References for presentation and compatibility are the [Steamworks achievements guide](https://partner.steamgames.com/doc/features/achievements), the [original PS2 game's PlayStation retrospective](https://blog.ja.playstation.com/?p=2874), the [PS4 trophy guide](https://www.powerpyx.com/shadow-of-the-colossus-ps4-remake-trophy-guide-roadmap/) and the [Recomp Achievements format](https://github.com/elripalda/RecompAchievements/blob/main/docs/SPEC.md).
