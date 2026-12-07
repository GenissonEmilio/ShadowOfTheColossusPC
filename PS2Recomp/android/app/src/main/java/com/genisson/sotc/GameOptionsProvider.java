package com.genisson.sotc;

import android.content.ContentProvider;
import android.content.ContentValues;
import android.content.Context;
import android.content.SharedPreferences;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;

/** Keeps the launcher and the separate game process on the same preferences instance. */
public final class GameOptionsProvider extends ContentProvider {
    @Override public boolean onCreate() { return true; }

    @Override public Bundle call(String method, String key, Bundle arguments) {
        SharedPreferences preferences = getContext().getSharedPreferences("sotc-game-options", Context.MODE_PRIVATE);
        switch (method) {
            case "read": {
                Bundle settings = new Bundle();
                settings.putFloatArray("options", GameOptions.readPreferences(preferences));
                return settings;
            }
            case "write":
                GameOptions.writePreference(preferences, GameOptions.Option.valueOf(key), arguments.getFloat("value"));
                return Bundle.EMPTY;
            default:
                throw new UnsupportedOperationException(method);
        }
    }

    @Override public Cursor query(Uri uri, String[] projection, String selection, String[] args, String sort) {
        throw new UnsupportedOperationException();
    }
    @Override public String getType(Uri uri) { return null; }
    @Override public Uri insert(Uri uri, ContentValues values) { throw new UnsupportedOperationException(); }
    @Override public int delete(Uri uri, String selection, String[] args) { throw new UnsupportedOperationException(); }
    @Override public int update(Uri uri, ContentValues values, String selection, String[] args) {
        throw new UnsupportedOperationException();
    }
}
