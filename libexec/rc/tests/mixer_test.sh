# SPDX-License-Identifier: BSD-2-Clause

# Exercise the installed service functions with a private state directory.
setup_mixer()
{
	sed -e '/^load_rc_config/,$d' -e 's|/var/db/|./|g' \
	    -e 's|/usr/sbin/mixer|fake_mixer|g' /etc/rc.d/mixer > service.sh ||
	    atf_fail "cannot read mixer service"
	. ./service.sh
}

atf_test_case failed_save
failed_save_body()
{
	setup_mixer
	fake_mixer()
	{
		echo partial
		return 1
	}
	echo previous > mixer0-state
	if mixer_save mixer0; then
		atf_fail "failed query was accepted"
	fi
	atf_check -o inline:"previous\n" cat mixer0-state
	fake_mixer() { return 0; }
	if mixer_save mixer0; then
		atf_fail "empty query was accepted"
	fi
	atf_check -o inline:"previous\n" cat mixer0-state
}

atf_init_test_cases()
{
	atf_add_test_case failed_save
}
