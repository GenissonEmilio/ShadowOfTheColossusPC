package com.genisson.sotc;

import android.content.Context;
import android.graphics.drawable.Drawable;
import android.util.Log;
import java.io.BufferedReader;
import java.io.File;
import java.io.FileNotFoundException;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.RandomAccessFile;
import java.nio.charset.StandardCharsets;
import java.util.Collections;
import java.util.HashMap;
import java.util.LinkedHashMap;
import java.util.Locale;
import java.util.Map;

final class AchievementCatalog {
    private static final String ASSETS = "achievements/";
    private static final String HEADER = "id\trarity\tpoints\tname_en\tdescription_en\tname_pt\tdescription_pt\ticon";

    enum Rarity {
        COMMON(R.string.achievement_common, 0xffbebbb1),
        UNCOMMON(R.string.achievement_uncommon, 0xff9ccbab),
        RARE(R.string.achievement_rare, 0xff9ac2f1),
        LEGENDARY(R.string.achievement_legendary, 0xfffdd785);

        final int label;
        final int color;

        Rarity(int label, int color) {
            this.label = label;
            this.color = color;
        }
    }

    record Text(String name, String description) {}

    record Badge(String id, Rarity rarity, int points, Text english, Text portuguese, String icon) {
        Text text(Locale locale, Map<String, Text> translations) {
            return "pt".equals(locale.getLanguage()) ? portuguese : translations.getOrDefault(id, english);
        }

        Drawable artwork(Context context) {
            try (InputStream stream = context.getAssets().open(ASSETS + icon)) {
                return Drawable.createFromStream(stream, null);
            } catch (IOException error) {
                Log.w("SOTC", "Could not load achievement artwork " + id, error);
                return null;
            }
        }
    }

    private final Map<String, Badge> badges;

    private AchievementCatalog(Map<String, Badge> badges) {
        this.badges = Collections.unmodifiableMap(badges);
    }

    static AchievementCatalog load(Context context) {
        Map<String, Badge> badges = new LinkedHashMap<>();
        try (BufferedReader reader = open(context, "catalog.tsv")) {
            if (!HEADER.equals(reader.readLine())) throw new IOException("Invalid achievement catalog header");
            String line;
            while ((line = reader.readLine()) != null) {
                String[] fields = line.split("\t", -1);
                if (fields.length != 8 || !fields[7].equals(fields[0] + ".png")) {
                    throw new IOException("Invalid achievement catalog row");
                }
                Rarity rarity = Rarity.valueOf(fields[1].toUpperCase(Locale.ROOT));
                Badge badge = new Badge(fields[0], rarity, Integer.parseInt(fields[2]),
                        new Text(fields[3], fields[4]), new Text(fields[5], fields[6]), fields[7]);
                if (badges.putIfAbsent(badge.id(), badge) != null) {
                    throw new IOException("Duplicate achievement " + badge.id());
                }
            }
        } catch (IOException | IllegalArgumentException error) {
            Log.e("SOTC", "Could not load the achievement catalog", error);
            badges.clear();
        }
        return new AchievementCatalog(badges);
    }

    Map<String, Badge> badges() { return badges; }

    Map<String, Text> translations(Context context, Locale locale) {
        String language = locale.getLanguage();
        if (!"es".equals(language) && !"ja".equals(language)) return Collections.emptyMap();
        Map<String, Text> translations = new HashMap<>();
        try (BufferedReader reader = open(context, "catalog-" + language + ".tsv")) {
            String line;
            while ((line = reader.readLine()) != null) {
                String[] fields = line.split("\t", -1);
                if (fields.length == 3 && badges.containsKey(fields[0])) {
                    translations.put(fields[0], new Text(fields[1], fields[2]));
                }
            }
        } catch (IOException error) {
            Log.w("SOTC", "Could not load achievement translations for " + language, error);
        }
        return translations;
    }

    Map<String, Long> progress(File filesDirectory) {
        // Native writes this file under the private working directory, beside memcards.
        Map<String, Long> progress = new HashMap<>();
        try (RandomAccessFile file = new RandomAccessFile(new File(filesDirectory, "achievements.tsv"), "r")) {
            long length = file.length();
            if (length > 512 * 1024) return progress;
            byte[] bytes = new byte[(int) length];
            file.readFully(bytes);
            String[] rows = new String(bytes, StandardCharsets.US_ASCII).split("\n", -1);
            // The writer can append in the game process. Count newline-terminated records only.
            for (int i = 0; i < Math.min(4096, rows.length - 1); i++) {
                String row = rows[i];
                if (row.endsWith("\r")) row = row.substring(0, row.length() - 1);
                int tab = row.indexOf('\t');
                if (tab <= 0 || tab > 64 || row.length() > 96) continue;
                String id = row.substring(0, tab);
                if (!badges.containsKey(id)) continue;
                String rawTimestamp = row.substring(tab + 1);
                if (rawTimestamp.isEmpty() || !rawTimestamp.chars().allMatch(c -> c >= '0' && c <= '9')) continue;
                try {
                    long timestamp = Long.parseLong(rawTimestamp);
                    if (timestamp > 0 && timestamp <= Long.MAX_VALUE / 1000) {
                        progress.merge(id, timestamp, Math::min);
                    }
                } catch (NumberFormatException malformedTimestamp) {
                    // Skip an out-of-range value without hiding valid unlocks.
                }
            }
        } catch (FileNotFoundException noProgressYet) {
            // New profiles have no history file until they earn their first badge.
        } catch (IOException error) {
            Log.w("SOTC", "Could not read achievement progress", error);
        }
        return progress;
    }

    private static BufferedReader open(Context context, String asset) throws IOException {
        return new BufferedReader(new InputStreamReader(context.getAssets().open(ASSETS + asset), StandardCharsets.UTF_8));
    }
}
