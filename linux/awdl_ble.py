#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Bounded BlueZ AirDrop wake advertisement for the user's own test session."""
import argparse
import os
import re
import secrets
import signal
import sys

ADV_IFACE = 'org.bluez.LEAdvertisement1'
MANAGER = 'org.bluez.LEAdvertisingManager1'
ADAPTER = 'org.bluez.Adapter1'
PROPS = 'org.freedesktop.DBus.Properties'
PATH = '/org/nekodrop/AirDropBeacon'
COMPANY = 0x004c
SECONDS = 55
INTERVAL_MS = 100


def payload(tag=None):
    # Pinned Owly 0.5.0 BLE-2/BLE-3/BLE-5: current v3, a random
    # three-byte tag, and zero contact hashes for Everyone-mode tests.
    # A random hash is not the same thing as an anonymous zero hash.
    tag = secrets.token_bytes(3) if tag is None else tag
    if len(tag) != 3:
        raise ValueError('expected a three-byte advertisement tag')
    return b'\x05\x12\x40' + tag + bytes(4) + b'\x03' + bytes(9)


def adapter_path(name):
    if not re.fullmatch(r'hci[0-9]{1,3}', name):
        raise ValueError('expected an adapter such as hci0')
    return '/org/bluez/' + name


def check_adapter(objects, name):
    path = adapter_path(name)
    interfaces = objects.get(path, {})
    if not interfaces.get(ADAPTER, {}).get('Powered') or MANAGER not in interfaces:
        raise RuntimeError('selected Bluetooth adapter is off or lacks LE advertising')
    if not interfaces[MANAGER].get('SupportedInstances', 0):
        raise RuntimeError('selected Bluetooth adapter has no supported LE advertisement instances')
    return path


def run(name, check=False):
    import dbus
    import dbus.service
    from dbus.mainloop.glib import DBusGMainLoop
    from gi.repository import GLib

    DBusGMainLoop(set_as_default=True)
    bus = dbus.SystemBus()
    objects = dbus.Interface(bus.get_object('org.bluez', '/'),
                             'org.freedesktop.DBus.ObjectManager').GetManagedObjects(timeout=5)
    path = check_adapter(objects, name)
    if check:
        print(f'BlueZ LE advertising available on {name}', flush=True)
        return 0
    manager = dbus.Interface(bus.get_object('org.bluez', path), MANAGER)
    loop = GLib.MainLoop()
    registered = False
    result = 1
    raw = payload()

    class Advertisement(dbus.service.Object):
        @dbus.service.method(PROPS, in_signature='s', out_signature='a{sv}')
        def GetAll(self, interface):
            if interface != ADV_IFACE:
                raise dbus.exceptions.DBusException('unknown interface',
                                                    name='org.freedesktop.DBus.Error.InvalidArgs')
            return {'Type': dbus.String('peripheral'),
                    'ManufacturerData': dbus.Dictionary({dbus.UInt16(COMPANY):
                                                          dbus.Array(raw, signature='y')}, signature='qv'),
                    'Includes': dbus.Array([], signature='s'),
                    'MinInterval': dbus.UInt32(INTERVAL_MS),
                    'MaxInterval': dbus.UInt32(INTERVAL_MS),
                    'Timeout': dbus.UInt16(SECONDS)}

        @dbus.service.method(ADV_IFACE, in_signature='', out_signature='')
        def Release(self):
            nonlocal registered
            registered = False
            loop.quit()

    ad = Advertisement(bus, PATH)

    def done():
        loop.quit()
        return False

    def started():
        nonlocal registered, result
        registered = True
        result = 0
        print(f'P3c3 BLE beacon registered on {name} (v3, zero contact hashes, '
              f'connectable, requested interval={INTERVAL_MS}ms, {SECONDS}s max)', flush=True)
        GLib.timeout_add_seconds(SECONDS, done)

    def failed(error):
        print(f'P3c3 BLE registration failed: {error.get_dbus_name()}', file=sys.stderr, flush=True)
        loop.quit()

    def startup_timeout():
        if not registered:
            loop.quit()
        return False

    for sig in (signal.SIGINT, signal.SIGTERM):
        GLib.unix_signal_add(GLib.PRIORITY_DEFAULT, sig, done)
    GLib.timeout_add_seconds(8, startup_timeout)
    try:
        manager.RegisterAdvertisement(dbus.ObjectPath(PATH), dbus.Dictionary({}, signature='sv'),
                                      reply_handler=started, error_handler=failed, timeout=6)
        loop.run()
    finally:
        if registered:
            try:
                manager.UnregisterAdvertisement(dbus.ObjectPath(PATH), timeout=3)
            except dbus.DBusException:
                # Closing our D-Bus connection also removes its advertisement.
                pass
        ad.remove_from_connection()
        print('P3c3 BLE beacon stopped', flush=True)
    return result


def selftest():
    raw = payload(b'\xa1\xb2\xc3')
    # Golden vector from pinned Owly proto/ble.rs anonymous_advert_layout.
    assert raw == bytes.fromhex('051240a1b2c30000000003000000000000000000')
    assert len(raw) == 20 and len(raw) + 4 <= 31
    assert raw[11:19] == bytes(8)
    assert INTERVAL_MS == 100
    for invalid in (b'', bytes(2), bytes(4), bytes(8)):
        try:
            payload(invalid)
        except ValueError:
            pass
        else:
            raise AssertionError('invalid tag accepted')
    assert adapter_path('hci0') == '/org/bluez/hci0'
    good = {adapter_path('hci0'): {ADAPTER: {'Powered': True}, MANAGER: {'SupportedInstances': 1}}}
    assert check_adapter(good, 'hci0') == adapter_path('hci0')
    for bad in ({}, {adapter_path('hci0'): {ADAPTER: {'Powered': False}, MANAGER: {'SupportedInstances': 1}}},
                {adapter_path('hci0'): {ADAPTER: {'Powered': True}, MANAGER: {'SupportedInstances': 0}}}):
        try:
            check_adapter(bad, 'hci0')
        except RuntimeError:
            pass
        else:
            raise AssertionError('unavailable adapter accepted')
    for bad in ('hci-1', 'hci0/../hci1', 'hci0000', ''):
        try:
            adapter_path(bad)
        except ValueError:
            pass
        else:
            raise AssertionError('invalid adapter accepted')
    print('AirDrop BLE payload/adapter policy fixture PASS')
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--adapter', default='hci0')
    parser.add_argument('--check', action='store_true')
    parser.add_argument('--self-test', action='store_true')
    args = parser.parse_args()
    if args.self_test:
        return selftest()
    if os.geteuid() == 0:
        parser.error('run the BLE helper as your regular user')
    try:
        return run(args.adapter, args.check)
    except ImportError:
        print('Install python-dbus and python-gobject for BlueZ advertising', file=sys.stderr)
    except Exception as e:
        print(f'P3c3 BLE unavailable: {type(e).__name__}: {e}', file=sys.stderr)
    return 1


if __name__ == '__main__':
    raise SystemExit(main())
