import { sensorColors } from './consts'
import type { Metric, Reading, Sensor, Source } from './consts'

export function valueOf(reading: Pick<Reading, Metric>, metric: Metric) {
  return metric === 'temperature' ? reading.temperature : reading.humidity * 100
}

export function formattedValue(reading: Pick<Reading, Metric> | undefined, metric: Metric) {
  if (!reading) return '—'
  return `${valueOf(reading, metric).toFixed(1)}${metric === 'temperature' ? '°C' : '%'}`
}

export function formatDate(timestamp: number, options: Intl.DateTimeFormatOptions) {
  return new Intl.DateTimeFormat(undefined, options).format(timestamp)
}

export function nearestReading(readings: Reading[], time: number) {
  return readings.reduce((nearest, reading) =>
    Math.abs(reading.timestamp - time) < Math.abs(nearest.timestamp - time) ? reading : nearest,
  )
}

export function selectedSourceIds(selectedIds: string[] | null, sources: Source[]): string[] {
  return (selectedIds ?? sources.map((source) => source.id))
    .filter((id) => sources.some((source) => source.id === id))
}

export function toggleSelectedSource(selectedIds: string[] | null, sources: Source[], id: string): string[] {
  const current = selectedSourceIds(selectedIds, sources)
  return current.includes(id) ? current.filter((item) => item !== id) : [...current, id]
}

export function groupSources(readings: Reading[], sensors: Sensor[]): Source[] {
  const grouped = new Map<string, Source>()
  // The catalog is in registration order, including sensors outside the selected time range.
  const catalog = new Map(sensors.map((sensor, index) => [sensor.uuid, {
    name: sensor.description,
    color: sensorColors[index % sensorColors.length],
  }]))
  for (const reading of readings) {
    const id = reading.uuid
    if (!grouped.has(id)) {
      const sensor = catalog.get(id)
      grouped.set(id, {
        id,
        name: sensor?.name ?? `Sensor ${id}`,
        color: sensor?.color ?? 'var(--color-text-muted)',
        readings: [],
      })
    }
    grouped.get(id)!.readings.push(reading)
  }
  return [...grouped.values()]
}
