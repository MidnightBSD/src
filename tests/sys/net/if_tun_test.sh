
. $(atf_get_srcdir)/../common/vnet.subr

atf_test_case "235704" "cleanup"
235704_head()
{
	atf_set descr "Test PR #235704"
	atf_set require.user root
}

235704_body()
{
	vnet_init
	vnet_mkjail one

	tun=$(jexec one ifconfig tun create)
	jexec one ifconfig ${tun} name foo
	atf_check -s exit:0 jexec one ifconfig foo destroy
}

235704_cleanup()
{
	vnet_cleanup
}

atf_test_case "transient" "cleanup"
transient_head()
{
	atf_set descr "Destroy transient tun and tap interfaces on final close"
	atf_set require.user root
	atf_set timeout 60
}

transient_body()
{
	vnet_init
	vnet_mkjail one
	helper="$(atf_get_srcdir)/transient_tuntap"

	for type in tun tap; do
		iface=$(jexec one ifconfig "$type" create) ||
		    atf_fail "Cannot create $type"
		for mode in default clear; do
			atf_check jexec one "$helper" "/dev/$iface" "$mode"
			atf_check -o not-empty jexec one ifconfig "$iface"
		done

		atf_check jexec one "$helper" "/dev/$iface" dup
		atf_check -s exit:1 -e match:"interface $iface does not exist" \
		    jexec one ifconfig "$iface"

		# The original device still refers to the renamed interface.
		iface=$(jexec one ifconfig "$type" create) ||
		    atf_fail "Cannot recreate $type"
		name="renamed$type"
		atf_check -o ignore jexec one ifconfig "$iface" name "$name"
		atf_check -o not-empty jexec one ifconfig "$name"
		atf_check jexec one "$helper" "/dev/$iface" exit
		atf_check -s exit:1 -e match:"interface $name does not exist" \
		    jexec one ifconfig "$name"
	done
}

transient_cleanup()
{
	vnet_cleanup
}

atf_init_test_cases()
{
	atf_add_test_case "235704"
	atf_add_test_case "transient"
}
