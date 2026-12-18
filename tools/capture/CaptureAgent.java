// XEiJ に -javaagent で組み込み、マウス操作と画面の保存を外から行う。
// コマンドファイルに 1 行 1 コマンドを書くと、順に実行してファイルを消す。
//   m X Y      マウスカーソルを X68000 の画面の (X,Y) へ動かす
//   b N        ボタンの状態 (0=離す 1=左 2=右)
//   w MS       待つ
//   shot PATH  画面を等倍の PNG で保存する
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

  static void shot(String path) throws Exception {
    int w = f("XEiJ", "pnlScreenWidth").getInt(null), h = f("XEiJ", "pnlScreenHeight").getInt(null);
    int stride = f("XEiJ", "PNL_BM_WIDTH").getInt(null);
    int[] bm = (int[]) f("XEiJ", "pnlBM").get(null);
    BufferedImage im = new BufferedImage(w, h, BufferedImage.TYPE_INT_RGB);
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) im.setRGB(x, y, bm[y * stride + x]);
    javax.imageio.ImageIO.write(im, "png", new File(path));
    System.out.println("shot " + path + " " + w + "x" + h);
  }

  static void run(String[] a) throws Exception {
    switch (a[0]) {
      case "m": move(Integer.parseInt(a[1]), Integer.parseInt(a[2])); break;
      case "b":
        f("Mouse", "musOnScreen").setBoolean(null, true);
        f("Mouse", "musData").setInt(null, Integer.parseInt(a[1]));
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
      default: System.out.println("unknown command: " + String.join(" ", a));
    }
  }

  public static void premain(String args, Instrumentation inst) {
    File cmd = new File(args);
    Thread t = new Thread(() -> {
      while (true) {
        try {
          Thread.sleep(50);
          if (!cmd.exists()) continue;
          for (String l : Files.readAllLines(cmd.toPath()))
            if (!l.isBlank() && !l.startsWith("#")) run(l.trim().split("\\s+"));
        } catch (Throwable e) {
          e.printStackTrace();
        }
        cmd.delete();
      }
    }, "capture-agent");
    t.setDaemon(true);
    t.start();
  }
}
