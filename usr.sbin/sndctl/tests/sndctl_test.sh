# SPDX-License-Identifier: BSD-2-Clause

require_pcm()
{
	unit=$(sysctl -n hw.snd.default_unit 2>/dev/null) ||
	    atf_skip "no sound driver"
	[ "$unit" -ge 0 ] || atf_skip "no default sound device"
}

atf_test_case properties
properties_body()
{
	require_pcm
	atf_check -o save:values sndctl -o -f "/dev/dsp$unit" play.rate rec.rate
	atf_check -o inline:"2\n" awk '
	    NR == 1 && /^play[.]rate=[0-9]+$/ { count++ }
	    NR == 2 && /^rec[.]rate=[0-9]+$/ { count++ }
	    END { if (NR != 2) exit 1; print count }
	' values
	if sysctl -n "dev.pcm.$unit.eq" >/dev/null 2>&1; then
		atf_check -o match:'^eq=[012]$' sndctl -o eq
	else
		atf_check -s exit:1 -e match:unavailable sndctl -o eq
		atf_check -o not-match:'^eq=' sndctl -o
	fi
}

atf_test_case invalid
invalid_body()
{
	require_pcm
	atf_check -s exit:1 -e match:failed sndctl unit=0
	atf_check -s exit:1 -e match:failed sndctl bitperfect=
	atf_check -s exit:1 -e match:'no such property' sndctl unknown
}

atf_init_test_cases()
{
	atf_add_test_case properties
	atf_add_test_case invalid
}
