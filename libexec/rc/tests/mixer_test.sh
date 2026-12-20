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
	if mixer_save 0 mixer0; then
		atf_fail "failed query was accepted"
	fi
	atf_check -o inline:"previous\n" cat mixer0-state
	fake_mixer() { return 0; }
	if mixer_save 0 mixer0; then
		atf_fail "empty query was accepted"
	fi
	atf_check -o inline:"previous\n" cat mixer0-state
}

atf_test_case migrate
migrate_body()
{
	setup_mixer
	mixer_save_default=NO
	mixer_save_settings=NO
	fake_mixer() { echo "$*" > applied; }
	printf 'vol 90:80 pcm 100:100 =rec mic +rec line' > mixer0-state
	mixer_restore 0 testcard start || atf_fail "legacy restore failed"
	atf_check -o inline:"-f /dev/mixer0 vol.volume=90%:80% pcm.volume=100%:100% mic.recsrc=set line.recsrc=add\n" cat applied
	echo 'mic.recsrc=add line.recsrc=add vol.mute=on' > testcard-state
	mixer_restore 3 testcard attach || atf_fail "attach restore failed"
	atf_check -o inline:"-f /dev/mixer3 mic.recsrc=set line.recsrc=add vol.mute=on\n" cat applied
	echo 'vol.volume=0.50:0.50 -f /dev/mixer9' > testcard-state
	if mixer_restore 3 testcard start; then
		atf_fail "unexpected mixer arguments accepted"
	fi
}

atf_test_case playback_only
playback_only_body()
{
	setup_mixer
	sysctl()
	{
		case "$2" in
		*.play.vchanrate) echo 44100 ;;
		*.rec.vchanrate) return 0 ;;
		*) return 1 ;;
		esac
	}
	mixer_settings 1 > saved || atf_fail "settings query failed"
	atf_check -o inline:"play.vchanrate 44100\n" cat saved
}

atf_test_case usb_identity
usb_identity_body()
{
	setup_mixer
	sysctl()
	{
		case "$2" in
		dev.pcm.0.%parent) echo uaudio0 ;;
		dev.pcm.3.%parent) echo uaudio2 ;;
		*.uaudio_index) echo "$child" ;;
		*.%pnpinfo) echo "vendor=0x1234 sernum=\"$serial\"" ;;
		*.%location) echo "bus=0 hubaddr=1 port=$port devaddr=2" ;;
		*.%parent) echo usbus0 ;;
		*) return 1 ;;
		esac
	}
	child=0
	port=1
	serial=abc
	id=$(mixer_id 0) || atf_fail "no identity"
	port=2
	[ "$id" = "$(mixer_id 3)" ] || atf_fail "renumbering lost device"
	child=1
	[ "$id" != "$(mixer_id 3)" ] || atf_fail "USB child collision"
	serial=
	id=$(mixer_id 3) || atf_fail "no port identity"
	port=4
	[ "$id" != "$(mixer_id 3)" ] || atf_fail "USB port collision"
}

atf_init_test_cases()
{
	atf_add_test_case failed_save
	atf_add_test_case migrate
	atf_add_test_case playback_only
	atf_add_test_case usb_identity
}
