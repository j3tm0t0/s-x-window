// XEiJ に -javaagent で組み込み、マウス操作と画面の保存を外から行う。
// 引数は「コマンドファイル<改行>出力先のディレクトリ」。
// コマンドファイルに 1 行 1 コマンドを書くと、順に実行してファイルを消す。
// 最後まで成功したときだけ、ファイルを消す前に「コマンドファイル.ok」を作る。
//   m X Y      マウスカーソルを X68000 の画面の (X,Y) へ動かす
//   b N        ボタンの状態 (0=離す 1=左 2=右)
//   w MS       待つ
//   shot NAME  画面を等倍の PNG で出力先のディレクトリに保存する。NAME は英数字と - _ に .png を付けたもの
//   pal        テキストパレットの 16 語を標準出力に出す
import java.awt.image.BufferedImage;
import java.io.File;
import java.lang.instrument.Instrumentation;
import java.nio.file.Files;

public class CaptureAgent {
  static java.lang.reflect.Field f(String cls, String name) throws Exception {
    return Class.forName("xeij." + cls).getField(name);
  }
  static int px, py;
  static File outDir;

  static void move(int x, int y) throws Exception {
    for (int k = 1; k <= 12; k++) {
      f("Mouse", "musOnScreen").setBoolean(null, true);
      f("Mouse", "musScreenX").setInt(null, px + (x - px) * k / 12);
      f("Mouse", "musScreenY").setInt(null, py + (y - py) * k / 12);
      Thread.sleep(25);
    }
    px = x;
    py = y;
    Thread.sleep(400);
  }

  static void shot(String name) throws Exception {
    if (!name.matches("[A-Za-z0-9_-]+\\.png")) throw new IllegalArgumentException("bad file name: " + name);
    if (Files.isDirectory(new File(outDir, name).toPath(), java.nio.file.LinkOption.NOFOLLOW_LINKS))
      throw new java.io.IOException("is a directory: " + name);
    // 仮のファイルに書いてから置き換える。同じ名前のシンボリックリンクがあっても、その先には書かない
    File file = new File(outDir, name), tmp = File.createTempFile("shot", ".tmp", outDir);
    int w, h;
    try {
      w = f("XEiJ", "pnlScreenWidth").getInt(null);
      h = f("XEiJ", "pnlScreenHeight").getInt(null);
      int stride = f("XEiJ", "PNL_BM_WIDTH").getInt(null);
      // 描画の途中を写さないように、続けて 2 回読んで同じになるまで待つ
      int[] bm = ((int[]) f("XEiJ", "pnlBM").get(null)).clone();
      for (int i = 0; ; i++) {
        Thread.sleep(20);
        int[] again = ((int[]) f("XEiJ", "pnlBM").get(null)).clone();
        boolean same = java.util.Arrays.equals(bm, again);
        bm = again;
        if (same) break;
        if (i == 100) throw new java.io.IOException("screen keeps changing: " + name);
      }
      BufferedImage im = new BufferedImage(w, h, BufferedImage.TYPE_INT_RGB);
      for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) im.setRGB(x, y, bm[y * stride + x]);
      if (!javax.imageio.ImageIO.write(im, "png", tmp)) throw new java.io.IOException("cannot write " + tmp);
      Files.move(tmp.toPath(), file.toPath(), java.nio.file.StandardCopyOption.REPLACE_EXISTING);
    } finally {
      Files.deleteIfExists(tmp.toPath());
    }
    System.out.println("shot " + file + " " + w + "x" + h);
  }

  static void run(String[] a) throws Exception {
    int args = a[0].equals("m") ? 2 : a[0].equals("pal") ? 0 : 1;
    if (a.length - 1 != args) throw new IllegalArgumentException("wrong number of arguments: " + String.join(" ", a));
    switch (a[0]) {
      case "m": move(Integer.parseInt(a[1]), Integer.parseInt(a[2])); break;
      case "b":
        int buttons = Integer.parseInt(a[1]);
        if (buttons < 0 || buttons > 2) throw new IllegalArgumentException("button must be 0, 1 or 2: " + a[1]);
        f("Mouse", "musOnScreen").setBoolean(null, true);
        f("Mouse", "musData").setInt(null, buttons);
        Thread.sleep(150);
        break;
      case "w": Thread.sleep(Integer.parseInt(a[1])); break;
      case "shot": shot(a[1]); break;
      case "pal": {
        int[] p = (int[]) f("VideoController", "vcnPal16TSPort").get(null);
        StringBuilder sb = new StringBuilder("pal");
        for (int i = 0; i < 16; i++) sb.append(String.format(" %04X", p[i]));
        System.out.println(sb);
        break;
      }
      default: throw new IllegalArgumentException("unknown command: " + String.join(" ", a));
    }
  }

  public static void premain(String args, Instrumentation inst) {
    String[] arg = args.split("\n", 2);
    File cmd = new File(arg[0]), ok = new File(arg[0] + ".ok");
    outDir = new File(arg[1]);
    Thread t = new Thread(() -> {
      while (true) {
        try {
          Thread.sleep(50);
          if (!cmd.exists()) continue;
          for (String l : Files.readAllLines(cmd.toPath()))
            if (!l.isBlank() && !l.startsWith("#")) run(l.trim().split("\\s+"));
          ok.createNewFile();
        } catch (Throwable e) {
          e.printStackTrace();
        }
        // 消せないと同じ台本を繰り返すので、XEiJ ごと終わる。capture.sh は XEiJ の終了を失敗とみなす
        if (!cmd.delete()) Runtime.getRuntime().halt(1);
      }
    }, "capture-agent");
    t.setDaemon(true);
    t.start();
  }
}
