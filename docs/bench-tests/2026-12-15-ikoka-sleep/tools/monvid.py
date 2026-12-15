# Logs one serial device, chosen by USB VID, with ms timestamps; re-opens after
# a reset / sleep (the port drops and may come back under another number).
# usage: monvid.py <VID hex> <logfile> <seconds>
import serial, serial.tools.list_ports, time, sys
vid = int(sys.argv[1], 16)
out = open(sys.argv[2], 'a', buffering=1, encoding='utf-8')
end = time.time() + float(sys.argv[3])

def ts():
    t = time.time()
    return time.strftime('%H:%M:%S', time.localtime(t)) + '.%03d' % int((t % 1) * 1000)

while time.time() < end:
    ports = [p.device for p in serial.tools.list_ports.comports() if p.vid == vid]
    if not ports:
        time.sleep(0.5)
        continue
    try:
        s = serial.Serial()
        s.port = ports[0]; s.baudrate = 115200
        s.dtr = True; s.rts = False      # LilyGo sim: DTR on or it stays silent, RTS low or it resets
        s.timeout = 0.2
        s.open()
        out.write(ts() + ' --- opened ' + ports[0] + '\n')
        while time.time() < end:
            l = s.readline()
            if l:
                out.write(ts() + ' ' + l.decode('utf-8', 'replace').rstrip() + '\n')
    except Exception as e:
        out.write(ts() + ' --- port closed (' + type(e).__name__ + ')\n')
        time.sleep(0.5)
