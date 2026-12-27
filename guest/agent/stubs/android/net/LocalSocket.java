package android.net; public class LocalSocket implements java.io.Closeable { public LocalSocket() {}
  public native void connect(LocalSocketAddress a) throws java.io.IOException;
  public native java.io.InputStream getInputStream() throws java.io.IOException;
  public native java.io.OutputStream getOutputStream() throws java.io.IOException;
  public native void close() throws java.io.IOException; }
