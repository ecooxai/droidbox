package android.net;

public abstract class NetworkAgent {
    public NetworkAgent(android.content.Context c, android.os.Looper l, String tag, NetworkCapabilities n, LinkProperties p, int score,
            NetworkAgentConfig config, NetworkProvider provider) {}
    public Network register() { return null; }
    public void markConnected() {}
    public void unregister() {}
    public final void sendLinkProperties(LinkProperties p) {}
    public final void sendNetworkCapabilities(NetworkCapabilities n) {}
}
