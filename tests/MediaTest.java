import android.media.MediaPlayer;

/** Plays the sound of a file with the guest's media server: CLASSPATH=JAR app_process / MediaTest FILE */
public class MediaTest {
    public static void main(String[] a) throws Exception {
        android.os.Looper.prepareMainLooper();
        MediaPlayer p = new MediaPlayer();
        p.setDataSource(a[0]);
        p.prepare();
        p.start();
        long t = System.nanoTime();
        Thread.sleep(3000);
        int at = p.getCurrentPosition();
        System.out.println("length " + p.getDuration() + " ms, after " + (System.nanoTime() - t) / 1000000 + " ms at " + at + " ms");
        p.release();
        System.out.println(at > 1500 && at < 4000 ? "MEDIA OK" : "MEDIA BAD");
        System.exit(0);
    }
}
