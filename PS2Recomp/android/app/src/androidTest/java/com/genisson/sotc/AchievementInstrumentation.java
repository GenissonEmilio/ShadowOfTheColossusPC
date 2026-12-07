package com.genisson.sotc;

import android.content.Context;
import android.content.ContextWrapper;
import android.view.View;
import android.widget.LinearLayout;
import android.widget.TextView;
import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.Collections;
import java.util.Locale;
import java.util.Map;

final class AchievementInstrumentation {
    static void verify(Context context) {
        try {
            verifyFixture(context);
        } catch (IOException error) {
            throw new AssertionError("could not create isolated achievement fixture", error);
        }
    }

    private static void verifyFixture(Context context) throws IOException {
        File directory = Files.createTempDirectory(context.getCacheDir().toPath(), "achievement-test-").toFile();
        File file = new File(directory, "achievements.tsv");
        Context fixture = new ContextWrapper(context) {
            @Override public File getFilesDir() { return directory; }
        };
        try {
            AchievementCatalog catalog = AchievementCatalog.load(fixture);
            check(catalog.badges().size() == 17, "achievement catalog is incomplete");
            AchievementCatalog.Badge first = catalog.badges().get("colossus_01");
            check(first != null && first.artwork(fixture) != null, "first badge artwork is missing");
            check(catalog.progress(directory).isEmpty(), "fresh profile unexpectedly has progress");

            Files.write(file.toPath(), String.join("\n", "", "colossus_01\t1700000100", "colossus_01\t1700000000\r",
                    "colossus_02\t+1700000000", "colossus_03\t99999999999999999999", "unknown\t1700000000",
                    "campaign_complete\t1700000200").getBytes(StandardCharsets.US_ASCII));
            check(catalog.progress(directory).equals(Collections.singletonMap("colossus_01", 1700000000L)),
                    "progress counted an incomplete or invalid append or lost the first unlock date");

            String[] titles = {"O chão estremece", "The Earth Trembles", "大地が震える", "La tierra tiembla"};
            AchievementToastView toast = new AchievementToastView(fixture, catalog);
            for (int i = 0; i < LauncherLanguage.CODES.length; i++) {
                String code = LauncherLanguage.CODES[i];
                Locale locale = Locale.forLanguageTag(code);
                Map<String, AchievementCatalog.Text> translations = catalog.translations(fixture, locale);
                if ("es".equals(code) || "ja".equals(code)) {
                    check(translations.keySet().equals(catalog.badges().keySet()), "missing catalog translations in " + code);
                }
                Context labels = LauncherLanguage.localized(fixture, code);
                toast.display(first.id(), labels);
                check(toast.getVisibility() == View.VISIBLE
                                && toast.getContentDescription().toString().endsWith(titles[i]),
                        "unlock notification did not follow the selected language " + code);
            }
            Context labels = LauncherLanguage.localized(fixture, "en");
            toast.display(null, labels);
            check(toast.getVisibility() == View.GONE, "dismissed achievement notification remained visible");

            LinearLayout panel = new LinearLayout(fixture);
            AchievementPanel.populate(labels, panel);
            TextView summary = (TextView) panel.getChildAt(0);
            check(summary.getText().toString().equals("1 of 17 unlocked"), "catalog totals do not reflect saved progress");
            check(panel.getChildCount() == 18, "catalog did not render every achievement");
        } finally {
            Files.deleteIfExists(file.toPath());
            Files.delete(directory.toPath());
        }
    }

    private static void check(boolean condition, String message) {
        if (!condition) throw new AssertionError(message);
    }
}
