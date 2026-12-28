package io.github.mk8redux;

import android.content.Context;
import android.content.res.AssetManager;
import android.system.ErrnoException;
import android.system.Os;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;

/** Where things are: the game in the app's own storage, the only place its code may run from; saves and logs where a file manager or a PC reaches them. */
final class Places {
    private Places() {}

    static File home(Context c) { return new File(c.getFilesDir(), "MK8 Redux"); }

    static File shared(Context c) {
        File there = c.getExternalFilesDir(null);
        return there == null ? home(c) : there;
    }

    static File program(Context c, String name) { return new File(c.getApplicationInfo().nativeLibraryDir, "lib" + name + ".so"); }

    /** The app's own files, after it was installed or updated. */
    static void engine(Context c) throws IOException {
        File engine = new File(home(c), "engine"), mark = new File(engine, "from");
        String now;
        try {
            now = String.valueOf(c.getPackageManager().getPackageInfo(c.getPackageName(), 0).lastUpdateTime);
        } catch (android.content.pm.PackageManager.NameNotFoundException error) {
            throw new IOException(error);
        }
        if (now.equals(read(mark))) {
            return;
        }
        new File(home(c), "game").mkdirs();
        engine.mkdirs();
        AssetManager assets = c.getAssets();
        for (String name : assets.list("engine")) {
            copy(assets, name, engine);
        }
        // the program looks for these beside the game
        copy(assets, "menu.font", new File(home(c), "game"));
        copy(assets, "font.ttf", new File(home(c), "game"));
        Files.write(mark.toPath(), now.getBytes());
    }

    private static void copy(AssetManager assets, String name, File to) throws IOException {
        try (InputStream in = assets.open("engine/" + name)) {
            Files.copy(in, new File(to, name).toPath(), StandardCopyOption.REPLACE_EXISTING);
        }
    }

    /** glslangValidator under its name, for a shader that wasn't made ahead; the folder it is in, for PATH. */
    static File tools(Context c) {
        File bin = new File(c.getFilesDir(), "bin"), link = new File(bin, "glslangValidator");
        bin.mkdirs();
        link.delete();                         // an update moves the app
        try {
            Os.symlink(program(c, "makeshaders").getPath(), link.getPath());
        } catch (ErrnoException ignored) {
        }
        return bin;
    }

    static String read(File file) {
        try {
            return new String(Files.readAllBytes(file.toPath()));
        } catch (IOException error) {
            return "";
        }
    }

    /** What the programs are, as src/pc.rs has it. */
    private static String stamp(Context c, String... names) {
        StringBuilder all = new StringBuilder();
        for (String line : read(new File(home(c), "engine/engine.sha256")).split("\n")) {
            if (line.length() > 66 && java.util.Arrays.asList(names).contains(line.substring(66))) {
                all.append(line, 0, 16);
            }
        }
        return all.toString();
    }

    /** The game is unpacked; after an update some of it may have to be made again. */
    static boolean unpacked(Context c) {
        File game = new File(home(c), "game");
        return new File(game, "content").isDirectory() && new File(game, "image.bin").isFile() && new File(game, "Turbo.rpx").isFile();
    }

    static boolean ready(Context c) {
        File game = new File(home(c), "game");
        return unpacked(c) && new File(game, "written.bin").isFile() && new File(home(c), "shaders/spirv.pack").isFile()
                && read(new File(game, "code.from")).equals(stamp(c, "mk8-redux"))
                && read(new File(game, "shaders.from")).equals(stamp(c, "makeshaders", "spirv.list"));
    }

    static void delete(File file) {
        File[] inside = Files.isSymbolicLink(file.toPath()) ? null : file.listFiles();
        for (File f : inside == null ? new File[0] : inside) {
            delete(f);
        }
        file.delete();
    }
}
