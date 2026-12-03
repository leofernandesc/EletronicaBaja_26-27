#!/usr/bin/env python3
"""Interactive UART monitor and host-side T10 RPM logger.

The .xls file is Excel 2003 SpreadsheetML. ESP32 streams measurements; this
computer-side program owns the file and handles GO/STOP locally.
"""

from __future__ import annotations

import argparse
import curses
from collections import deque
from datetime import datetime
import re
import sys
import time
from pathlib import Path
from xml.sax.saxutils import escape

import serial


HEADERS = (
    "timestamp_local",
    "boot_id",
    "run_id",
    "uptime_ms",
    "gpio",
    "edge",
    "level",
    "gap_events_total",
    "delta",
    "gaps_per_rev_assumed",
    "period_us",
    "freq_hz",
    "rpm_est",
    "last_us",
    "last_age_ms",
    "state",
)
NUMERIC_COLUMNS = {
    "uptime_ms",
    "gpio",
    "level",
    "gap_events_total",
    "delta",
    "gaps_per_rev_assumed",
    "period_us",
    "freq_hz",
    "rpm_est",
    "last_us",
    "last_age_ms",
}
NUMBER_RE = re.compile(r"^[+-]?(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][+-]?\d+)?$")
TEST_LINE_RE = re.compile(r"^\[(T\d+)\]")
T10_SAMPLE_KEY_FIELDS = ("boot", "run", "GAP_EVENTS_TOTAL", "LAST_US", "STATE")
XML_CLOSE = "</Table></Worksheet></Workbook>\n"


def xml_text(value: object) -> str:
    text = str(value)
    text = "".join(ch for ch in text if ch in "\t\n\r" or ord(ch) >= 0x20)
    return escape(text)


class SpreadsheetXml:
    """Small streaming writer for Excel 2003 XML spreadsheets saved as .xls."""

    def __init__(self, path: Path) -> None:
        self.path = path
        self.file = path.open("x", encoding="utf-8", newline="")
        self.closed = False
        self.file.write(
            '<?xml version="1.0"?>\n'
            '<?mso-application progid="Excel.Sheet"?>\n'
            '<Workbook xmlns="urn:schemas-microsoft-com:office:spreadsheet"\n'
            ' xmlns:o="urn:schemas-microsoft-com:office:office"\n'
            ' xmlns:x="urn:schemas-microsoft-com:office:excel"\n'
            ' xmlns:ss="urn:schemas-microsoft-com:office:spreadsheet">\n'
            '<Worksheet ss:Name="T10 RPM"><Table>\n'
        )
        self.write_row(HEADERS)
        self.file.flush()

    def write_row(self, values: tuple[object, ...]) -> None:
        cells = []
        for header, value in zip(HEADERS, values):
            if value is None:
                value = ""
            value_text = str(value)
            if header in NUMERIC_COLUMNS and NUMBER_RE.fullmatch(value_text):
                cell_type = "Number"
            else:
                cell_type = "String"
            cells.append(
                f'<Cell><Data ss:Type="{cell_type}">{xml_text(value_text)}</Data></Cell>'
            )
        self.file.write("<Row>" + "".join(cells) + "</Row>\n")
        self.file.flush()

    def close(self) -> None:
        if self.closed:
            return
        try:
            self.file.write(XML_CLOSE)
            self.file.flush()
        finally:
            self.file.close()
            self.closed = True


class SerialXlsMonitor:
    def __init__(self, port: serial.Serial, output_dir: Path) -> None:
        self.port = port
        self.output_dir = output_dir.expanduser()
        self.lines: deque[str] = deque(maxlen=400)
        self.rx_buffer = bytearray()
        self.command_buffer = ""
        self.latest_t10_fields: dict[str, str] = {}
        self.last_logged_sample: tuple[str, ...] | None = None
        self.current_test: str | None = None
        self.t10_ready = False
        self.workbook: SpreadsheetXml | None = None
        self.status = "T10 será iniciado automaticamente; aguarde INIT_OK e use GO/STOP."
        self.auto_t10_at = time.monotonic() + 2.0
        self.auto_t10_sent = False

    def stop_recording(self, reason: str) -> None:
        if self.workbook is None:
            return
        path = self.workbook.path
        try:
            self.workbook.close()
        except OSError as exc:
            self.status = f"Erro ao finalizar {path.name}: {exc}"
            self.workbook = None
            return
        self.workbook = None
        self.status = f"Arquivo fechado ({reason}): {path.name}"

    def start_recording(self) -> None:
        if self.current_test != "T10" or not self.t10_ready:
            self.status = "GO recusado: selecione T10 e aguarde INIT_OK."
            return

        # Every GO creates a distinct file, including GO typed while recording.
        self.stop_recording("novo GO")
        try:
            self.output_dir.mkdir(parents=True, exist_ok=True)
            stamp = datetime.now().astimezone().strftime("%Y%m%d_%H%M%S_%f")
            base = f"speed_t10_rpm_{stamp}"
            path = self.output_dir / f"{base}.xls"
            suffix = 1
            while path.exists():
                path = self.output_dir / f"{base}_{suffix}.xls"
                suffix += 1
            self.workbook = SpreadsheetXml(path)
            self.last_logged_sample = None
            self.status = f"Gravando RPM_EST em {path}"
        except OSError as exc:
            self.workbook = None
            self.status = f"Falha ao criar arquivo .xls: {exc}"

    @staticmethod
    def parse_fields(line: str) -> dict[str, str]:
        fields: dict[str, str] = {}
        for token in line.split()[1:]:
            if "=" in token:
                key, value = token.split("=", 1)
                fields[key] = value
        return fields

    @staticmethod
    def format_t10_sample(fields: dict[str, str]) -> str:
        """Keep the live T10 stream readable on a narrow terminal."""
        return (
            f"[T10] RPM_EST={fields.get('RPM_EST', '--')} | "
            f"PULSOS={fields.get('GAP_EVENTS_TOTAL', '--')} "
            f"(+{fields.get('DELTA', '--')}) | "
            f"PERIODO={fields.get('PERIOD_US', '--')}us | "
            f"FREQ={fields.get('FREQ_HZ', '--')}Hz | "
            f"{fields.get('STATE', 'SEM_ESTADO')}"
        )

    def handle_serial_line(self, line: str) -> None:
        fields = self.parse_fields(line) if line.startswith("[T10]") else {}
        if "RPM_EST" in fields and all(key in fields for key in T10_SAMPLE_KEY_FIELDS):
            self.handle_t10_sample(fields)
            return

        self.lines.append(line)

        if line.startswith("[BOOT]"):
            self.current_test = None
            self.t10_ready = False
            self.latest_t10_fields = {}
            self.stop_recording("boot do ESP32")
            return

        test_match = TEST_LINE_RE.match(line)
        if test_match:
            new_test = test_match.group(1)
            if new_test == "T10" and " START " in line:
                self.t10_ready = False
                self.latest_t10_fields = {}
                self.stop_recording("T10 reiniciado")
            if new_test != self.current_test:
                self.current_test = new_test
                self.t10_ready = False
                if new_test != "T10":
                    self.latest_t10_fields = {}
                    self.stop_recording(f"mudança para {new_test}")
            if "INIT_OK" in line:
                self.t10_ready = new_test == "T10"
            elif "INIT_ERROR=" in line:
                self.t10_ready = False
                self.stop_recording("erro de inicialização")

    def handle_t10_sample(self, fields: dict[str, str]) -> None:
        sample = tuple(fields[key] for key in T10_SAMPLE_KEY_FIELDS)
        previous = tuple(self.latest_t10_fields.get(key)
                         for key in T10_SAMPLE_KEY_FIELDS)
        self.latest_t10_fields = fields
        if sample != previous:
            self.lines.append(self.format_t10_sample(fields))
        if self.workbook is None or sample == self.last_logged_sample:
            return

        row = (
            datetime.now().astimezone().isoformat(timespec="milliseconds"),
            fields.get("boot"),
            fields.get("run"),
            fields.get("up_ms"),
            fields.get("GPIO"),
            fields.get("EDGE"),
            fields.get("LEVEL"),
            fields.get("GAP_EVENTS_TOTAL"),
            fields.get("DELTA"),
            fields.get("GAPS_PER_REV_ASSUMED"),
            fields.get("PERIOD_US"),
            fields.get("FREQ_HZ"),
            fields.get("RPM_EST"),
            fields.get("LAST_US"),
            fields.get("LAST_AGE_MS"),
            fields.get("STATE"),
        )
        try:
            self.workbook.write_row(row)
            self.last_logged_sample = sample
        except OSError as exc:
            self.stop_recording("erro de escrita")
            self.status = f"Gravação interrompida: {exc}"

    def send_command(self, command: str) -> bool:
        normalized = command.strip()
        if not normalized:
            return True
        lowered = normalized.casefold()
        if lowered == "go":
            self.start_recording()
            return True
        if lowered == "stop":
            if self.workbook is None:
                self.status = "Nenhum arquivo está gravando."
            else:
                self.stop_recording("STOP")
            return True
        if lowered in {"q", "quit", "exit"}:
            self.stop_recording("saída do monitor")
            return False
        try:
            self.port.write((normalized + "\r\n").encode("utf-8"))
            self.status = f"Enviado ao ESP32: {normalized}"
        except serial.SerialException as exc:
            self.status = f"Falha ao transmitir: {exc}"
        return True

    def read_serial(self) -> None:
        try:
            data = self.port.read(self.port.in_waiting or 1)
        except serial.SerialException as exc:
            self.status = f"Falha na serial: {exc}"
            return
        if not data:
            return
        self.rx_buffer.extend(data)
        while b"\n" in self.rx_buffer:
            raw_line, _, remainder = self.rx_buffer.partition(b"\n")
            self.rx_buffer = bytearray(remainder)
            line = raw_line.decode("utf-8", errors="replace").rstrip("\r")
            self.handle_serial_line(line)

    @staticmethod
    def add_text(screen: curses.window, y: int, x: int, text: str, width: int) -> None:
        if width <= 0:
            return
        try:
            screen.addnstr(y, x, text.replace("\t", " "), width)
        except curses.error:
            pass

    def draw(self, screen: curses.window) -> None:
        screen.erase()
        height, width = screen.getmaxyx()
        self.add_text(
            screen,
            0,
            0,
            "BAJA UEA - T10 serial/XLS | GO cria arquivo novo | STOP fecha | Q sai",
            width - 1,
        )
        mode = self.current_test or "aguardando"
        recording = self.workbook.path.name if self.workbook else "nao"
        self.add_text(
            screen,
            1,
            0,
            f"Porta={self.port.port} baud=115200 modo={mode} gravação={recording}",
            width - 1,
        )

        fields = self.latest_t10_fields
        rpm = fields.get("RPM_EST", "--")
        state = fields.get("STATE", "aguardando T10")
        frequency = fields.get("FREQ_HZ", "--")
        period = fields.get("PERIOD_US", "--")
        pulses = fields.get("GAP_EVENTS_TOTAL", "--")
        age = fields.get("LAST_AGE_MS", "--")
        edge = fields.get("EDGE", "--")
        self.add_text(
            screen,
            2,
            0,
            f"RPM_EST={rpm} rpm | ESTADO={state} | FREQ={frequency} Hz",
            width - 1,
        )
        self.add_text(
            screen,
            3,
            0,
            f"PULSOS={pulses} | PERIODO={period} us | IDADE={age} ms | BORDA={edge}",
            width - 1,
        )

        first_output = 5
        last_output = max(first_output, height - 3)
        visible_count = last_output - first_output
        visible_lines = list(self.lines)[-visible_count:] if visible_count else []
        start_y = last_output - len(visible_lines)
        for offset, line in enumerate(visible_lines):
            self.add_text(screen, start_y + offset, 0, line, width - 1)

        self.add_text(screen, height - 2, 0, self.status, width - 1)
        prompt = "T10: go/stop local; demais comandos seguem ao ESP32 > "
        display_input = self.command_buffer[-max(0, width - len(prompt) - 1) :]
        self.add_text(screen, height - 1, 0, prompt + display_input, width - 1)
        screen.refresh()

    def run(self, screen: curses.window) -> None:
        curses.noecho()
        curses.cbreak()
        screen.keypad(True)
        screen.timeout(50)
        try:
            curses.curs_set(0)
        except curses.error:
            pass

        running = True
        while running:
            self.read_serial()
            if not self.auto_t10_sent and time.monotonic() >= self.auto_t10_at:
                try:
                    self.port.write(b"T10\r\n")
                    self.status = "T10 solicitado automaticamente; aguardando INIT_OK."
                except serial.SerialException as exc:
                    self.status = f"Falha ao iniciar T10: {exc}"
                self.auto_t10_sent = True
            self.draw(screen)
            key = screen.getch()
            if key in (curses.KEY_ENTER, 10, 13):
                command = self.command_buffer
                self.command_buffer = ""
                running = self.send_command(command)
            elif key in (curses.KEY_BACKSPACE, 8, 127):
                self.command_buffer = self.command_buffer[:-1]
            elif 32 <= key <= 126 and len(self.command_buffer) < 120:
                self.command_buffer += chr(key)


def main() -> int:
    parser = argparse.ArgumentParser(
        description="UART monitor for T10 with GO/STOP Excel .xls logging."
    )
    parser.add_argument("--port", default="/dev/ttyUSB0")
    parser.add_argument("--baud", type=int, default=115200)
    parser.add_argument(
        "--output-dir", type=Path, default=Path.home() / "Downloads"
    )
    args = parser.parse_args()

    port = serial.Serial()
    port.port = args.port
    port.baudrate = args.baud
    port.timeout = 0.05
    port.write_timeout = 1
    port.dtr = False
    port.rts = False
    monitor: SerialXlsMonitor | None = None
    try:
        port.open()
        monitor = SerialXlsMonitor(port, args.output_dir)
        curses.wrapper(monitor.run)
    except KeyboardInterrupt:
        return 130
    except serial.SerialException as exc:
        print(f"Não foi possível abrir {args.port}: {exc}", file=sys.stderr)
        return 2
    finally:
        if monitor is not None:
            monitor.stop_recording("monitor encerrado")
        if port.is_open:
            port.close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
