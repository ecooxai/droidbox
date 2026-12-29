/* Preloaded into servicemanager. It loads its list of SELinux contexts again when the policy has changed, and without
 * SELinux, as in the guest, takes the error for a change: at every lookup, which took up to a sixth of a processor. */
__attribute__((visibility("default"))) int selinux_status_updated(void) { return 0; }
