package com.droidbox.guest;

import android.content.Context;
import android.net.IpPrefix;
import android.net.LinkAddress;
import android.net.LinkProperties;
import android.net.NetworkAgent;
import android.net.NetworkAgentConfig;
import android.net.NetworkCapabilities;
import android.net.NetworkProvider;
import android.net.RouteInfo;
import android.os.FileObserver;
import android.os.Handler;
import android.os.HandlerThread;
import android.util.Log;
import com.android.server.SystemService;
import java.io.File;
import java.net.InetAddress;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.List;

/** Started by Android's system server, as the overlay next to this asks for. Shows Android the host's connection to
 *  the network as its own: programs reach it without more, but ask Android first whether there is one. */
public final class Services extends SystemService {
    private static final String TAG = "droidbox";
    private static final int PHASE_THIRD_PARTY_APPS_CAN_START = 600;
    /** Written by the host; lines of "interface NAME", "address IP/LENGTH", "dns IP" and "unmetered". Empty without a connection. */
    private static final File NETWORK = new File("/dev/droidbox/network");
    private static final int SCORE = 70;

    private FileObserver watcher;
    private Handler handler;
    private NetworkProvider provider;
    private NetworkAgent agent;
    private List<String> told = new ArrayList<>();

    public Services(Context c) { super(c); }

    /** Programs that are not there, but that Android looks for each second, or uses without asking whether they are there.
     *  To each call these answer nothing, which is read as 0, an empty list or no object. */
    @Override public void onStart() {
        for (String name : new String[] {"storaged", "usb"}) {
            try {
                Class<?> m = Class.forName("android.os.ServiceManager");
                if (m.getMethod("checkService", String.class).invoke(null, name) == null)
                    m.getMethod("addService", String.class, android.os.IBinder.class).invoke(null, name, new android.os.Binder());
            } catch (ReflectiveOperationException e) {
                Log.w(TAG, name, e);
            }
        }
    }

    @Override public void onBootPhase(int phase) {
        if (phase == PHASE_THIRD_PARTY_APPS_CAN_START) {
            HandlerThread t = new HandlerThread(TAG);
            t.start();
            handler = new Handler(t.getLooper());
            provider = new NetworkProvider(getContext(), t.getLooper(), TAG);
            watcher = new FileObserver(NETWORK.getParentFile(), FileObserver.CLOSE_WRITE | FileObserver.MOVED_TO) {
                @Override public void onEvent(int event, String name) {
                    if (NETWORK.getName().equals(name)) handler.post(Services.this::update);
                }
            };
            watcher.startWatching();
            handler.post(this::update);
        }
    }

    private void update() {
        try {
            List<String> now = NETWORK.exists() ? Files.readAllLines(NETWORK.toPath()) : new ArrayList<>();
            if (now.equals(told)) return;
            told = now;
            if (agent != null) agent.unregister();
            agent = null;
            if (now.isEmpty()) return;
            LinkProperties p = new LinkProperties();
            List<InetAddress> dns = new ArrayList<>();
            List<LinkAddress> addresses = new ArrayList<>();
            String device = "lo";
            boolean six = false;
            NetworkCapabilities n = new NetworkCapabilities().addTransportType(3 /* ETHERNET */).addCapability(12 /* INTERNET */)
                    .addCapability(13 /* NOT_RESTRICTED */).addCapability(14 /* TRUSTED */).addCapability(15 /* NOT_VPN */)
                    .addCapability(18 /* NOT_ROAMING */).addCapability(20 /* NOT_CONGESTED */).addCapability(21 /* NOT_SUSPENDED */);
            for (String line : now) {
                String[] w = line.split(" ");
                switch (w[0]) {
                    case "interface": device = w[1]; break;
                    case "address": addresses.add(new LinkAddress(w[1])); six |= w[1].contains(":") && !w[1].startsWith("fe80"); break;
                    case "dns": dns.add(InetAddress.getByName(w[1])); break;
                    case "unmetered": n.addCapability(11 /* NOT_METERED */); break;
                    default: break;
                }
            }
            p.setInterfaceName(device);
            p.setLinkAddresses(addresses);
            p.setDnsServers(dns);
            p.addRoute(new RouteInfo(new IpPrefix("0.0.0.0/0"), null, device));
            if (six) p.addRoute(new RouteInfo(new IpPrefix("::/0"), null, device));
            agent = new NetworkAgent(getContext(), handler.getLooper(), TAG, n, p, SCORE, new NetworkAgentConfig(), provider) {};
            agent.register();
            agent.markConnected();
        } catch (Exception e) {
            Log.e(TAG, "no network", e);
        }
    }
}
