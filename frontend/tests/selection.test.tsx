import { afterEach, beforeEach, expect, test, vi } from 'vitest'
import { cleanup, render, screen, waitFor, within } from '@testing-library/react'
import userEvent from '@testing-library/user-event'
import '@testing-library/jest-dom/vitest'
import App from '../src/App'

const sensors = [
  { uuid: 'aaaaaaaa-aaaa-4aaa-aaaa-aaaaaaaaaaaa', description: 'Bathroom' },
  { uuid: 'bbbbbbbb-bbbb-4bbb-bbbb-bbbbbbbbbbbb', description: 'Balcony' },
]
const readings = sensors.map((sensor, index) => ({
  uuid: sensor.uuid, temperature: 24 - index * 16, humidity: 0.48 - index * 0.1,
  lowbattery: index === 1, timestamp: Date.now() - 60_000,
}))
const summaries = sensors.map((sensor, index) => ({
  uuid: sensor.uuid, average_temperature: 23.5 - index * 16,
  average_humidity: 0.46 - index * 0.1, lowbattery: index === 1,
  latest_timestamp: readings[index].timestamp,
}))

function mockApi(availableSensors = sensors, availableReadings = readings, availableSummaries = summaries) {
  vi.stubGlobal('fetch', vi.fn((url: string) => {
    const data = url === '/api/collector/devices' ? availableSensors
      : url === '/api/collector/readings/today' ? availableSummaries
      : url === '/api/collector/readings?period=day' ? availableReadings : null
    if (data === null) throw new Error(`Unexpected request: ${url}`)
    return Promise.resolve({ ok: true, json: async () => data })
  }))
}

beforeEach(() => mockApi())

afterEach(() => {
  cleanup()
  vi.unstubAllGlobals()
})

async function loadDashboard() {
  const user = userEvent.setup()
  render(<App />)
  await screen.findByRole('button', { name: 'Bathroom, selected' })
  expect(screen.getByRole('button', { name: 'Balcony, selected' })).toBeInTheDocument()
  expect(document.querySelectorAll('path.data-line')).toHaveLength(2)
  return user
}

async function pickReading(user: ReturnType<typeof userEvent.setup>) {
  screen.getByRole('slider', { name: 'Select reading date' }).focus()
  await user.keyboard('{End}')
}

function lines() {
  return document.querySelectorAll('path.data-line')
}

function selectedReadings() {
  return document.querySelectorAll('.reading-row')
}

test('Overview defaults to Bathroom and switches its cards to Balcony without changing chart selection', async () => {
  const user = await loadDashboard()
  const overview = screen.getByRole('region', { name: 'Sensor summary for the last 24 hours' })
  expect(screen.getByRole('radio', { name: 'Bathroom' })).toBeChecked()
  expect(within(overview).getByText('23.5°C')).toBeInTheDocument()
  expect(within(overview).getByText('46.0%')).toBeInTheDocument()
  expect(within(overview).getByText('OK')).toBeInTheDocument()
  expect(within(overview).getAllByText('Average over the last 24 hours')).toHaveLength(2)
  expect(within(overview).getByText(/Last recorded/)).toBeInTheDocument()

  await user.click(screen.getByRole('radio', { name: 'Balcony' }))
  expect(screen.getByRole('radio', { name: 'Balcony' })).toBeChecked()
  expect(screen.getByRole('radio', { name: 'Bathroom' })).not.toBeChecked()
  expect(within(overview).getByText('7.5°C')).toBeInTheDocument()
  expect(within(overview).getByText('36.0%')).toBeInTheDocument()
  expect(within(overview).getByText('Low')).toBeInTheDocument()
  expect(within(overview).queryByText('23.5°C')).not.toBeInTheDocument()
  expect(screen.getByRole('button', { name: 'Bathroom, selected' })).toBeInTheDocument()
  expect(screen.getByRole('button', { name: 'Balcony, selected' })).toBeInTheDocument()

  screen.getByRole('radio', { name: 'Balcony' }).focus()
  await user.keyboard('{ArrowLeft}')
  expect(screen.getByRole('radio', { name: 'Bathroom' })).toBeChecked()
  expect(within(overview).getByText('23.5°C')).toBeInTheDocument()
})

test('renaming a collector device updates its name throughout the dashboard', async () => {
  const get = fetch
  const requests = vi.fn((url: string, options?: RequestInit) => {
    if (options?.method === 'PATCH') {
      expect(url).toBe(`/api/collector/devices/${sensors[0].uuid}`)
      expect(options.headers).toEqual({ 'Content-Type': 'application/json' })
      expect(JSON.parse(options.body as string)).toEqual({ description: 'Kitchen' })
      return Promise.resolve({ ok: true, json: async () => ({ ...sensors[0], description: 'Kitchen' }) })
    }
    return get(url)
  })
  vi.stubGlobal('fetch', requests)
  const user = await loadDashboard()
  const handle = screen.getByRole('button', { name: 'Rename' })
  expect(handle).toHaveAttribute('aria-expanded', 'false')
  await user.click(handle)
  expect(handle).toHaveAttribute('aria-expanded', 'true')
  expect(screen.getByText('Bathroom', { selector: 'strong' })).toBeInTheDocument()
  expect(screen.getByText(sensors[0].uuid)).toBeInTheDocument()
  expect(screen.getByLabelText('New sensor name')).toHaveValue('Bathroom')
  await user.clear(screen.getByLabelText('New sensor name'))
  await user.type(screen.getByLabelText('New sensor name'), ' Kitchen ')
  await user.click(screen.getByRole('button', { name: 'Save' }))
  expect(await screen.findByRole('radio', { name: 'Kitchen' })).toBeChecked()
  expect(handle).toHaveAttribute('aria-expanded', 'false')
  expect(screen.getByRole('button', { name: 'Kitchen, selected' })).toBeInTheDocument()
  await pickReading(user)
  expect(selectedReadings()[0]).toHaveTextContent('Kitchen')
  expect(requests).toHaveBeenCalledWith(`/api/collector/devices/${sensors[0].uuid}`, expect.objectContaining({ method: 'PATCH' }))
})

test('failed rename keeps the old name and shows an error', async () => {
  const get = fetch
  vi.stubGlobal('fetch', vi.fn((url: string, options?: RequestInit) =>
    options?.method === 'PATCH' ? Promise.resolve({ ok: false, status: 500 }) : get(url),
  ))
  const user = await loadDashboard()
  await user.click(screen.getByRole('button', { name: 'Rename' }))
  await user.click(screen.getByRole('button', { name: 'Save' }))
  expect(await screen.findByRole('alert')).toHaveTextContent('Could not rename sensor (500)')
  expect(screen.getByRole('radio', { name: 'Bathroom' })).toBeChecked()
})

test('Update requests a handoff without a browser token and reloads the chart and summaries', async () => {
  const get = fetch
  let finish!: (response: Response) => void
  const pending = new Promise<Response>((resolve) => { finish = resolve })
  const requests = vi.fn((url: string, options?: RequestInit) => options?.method === 'POST' ? pending : get(url, options))
  vi.stubGlobal('fetch', requests)
  const user = await loadDashboard()
  const explore = screen.getByRole('region', { name: 'The bigger picture.' })
  const update = within(explore).getByRole('button', { name: 'Update' })
  await user.click(update)
  expect(update).toBeDisabled()
  expect(within(explore).getByText('Checking the Pi…')).toBeInTheDocument()
  expect(requests).toHaveBeenCalledWith('/api/collector/upload', { method: 'POST', redirect: 'error' })
  finish(new Response(JSON.stringify({ uploaded: 12 })))
  expect(await within(explore).findByText('Fetched 12 records')).toBeInTheDocument()
  expect(within(explore).queryByLabelText('Update token')).not.toBeInTheDocument()
  await waitFor(() => {
    for (const path of ['/api/collector/devices', '/api/collector/readings?period=day', '/api/collector/readings/today']) {
      expect(requests.mock.calls.filter(([url]) => url === path)).toHaveLength(2)
    }
  })
})

test('Update reports no updates for an empty queue, not for a failed request', async () => {
  const get = fetch
  const upload = vi.fn()
    .mockResolvedValueOnce(new Response(JSON.stringify({ uploaded: 0 })))
    .mockResolvedValueOnce(new Response(null, { status: 409 }))
  vi.stubGlobal('fetch', vi.fn((url: string, options?: RequestInit) =>
    options?.method === 'POST' ? upload() : get(url, options),
  ))
  const user = await loadDashboard()
  const update = screen.getByRole('button', { name: 'Update' })
  await user.click(update)
  expect(await screen.findByText('No updates')).toBeInTheDocument()
  await user.click(update)
  expect(await screen.findByText('An update is already running.')).toBeInTheDocument()
  expect(screen.queryByText('No updates')).not.toBeInTheDocument()
  expect(upload).toHaveBeenCalledTimes(2)
})

test('Update reports missing backend configuration without asking for a token', async () => {
  const get = fetch
  vi.stubGlobal('fetch', vi.fn((url: string, options?: RequestInit) =>
    options?.method === 'POST' ? Promise.resolve(new Response(null, { status: 503 })) : get(url, options),
  ))
  const user = await loadDashboard()
  const update = screen.getByRole('button', { name: 'Update' })
  await user.click(update)
  expect(await screen.findByText('Update is not configured.')).toBeInTheDocument()
  expect(screen.queryByLabelText('Update token')).not.toBeInTheDocument()
  expect(update).toBeEnabled()
})

test('rename handle rolls the panel open and closed without submitting', async () => {
  const user = await loadDashboard()
  const handle = screen.getByRole('button', { name: 'Rename' })
  const panel = document.getElementById('rename-panel')!
  expect(panel).toHaveAttribute('aria-hidden', 'true')
  expect(screen.queryByRole('textbox', { name: 'New sensor name' })).not.toBeInTheDocument()
  await user.click(handle)
  expect(panel).toHaveAttribute('aria-hidden', 'false')
  expect(screen.getByRole('textbox', { name: 'New sensor name' })).toBeEnabled()
  await user.click(handle)
  expect(handle).toHaveAttribute('aria-expanded', 'false')
  expect(panel).toHaveAttribute('aria-hidden', 'true')
  expect(screen.getByRole('textbox', { name: 'New sensor name', hidden: true })).toBeDisabled()
})

test('newly registered collector devices appear under their default name without readings', async () => {
  mockApi([{ uuid: sensors[0].uuid, description: 'sensor 1' }], [], [])
  render(<App />)
  expect(await screen.findByRole('radio', { name: 'sensor 1' })).toBeChecked()
})

test('Overview shows an empty state when the chosen sensor has no recent readings', async () => {
  mockApi(sensors, [readings[0]], [summaries[0]])
  const user = userEvent.setup()
  render(<App />)
  await screen.findByRole('radio', { name: 'Balcony' })
  await user.click(screen.getByRole('radio', { name: 'Balcony' }))
  const overview = screen.getByRole('region', { name: 'Sensor summary for the last 24 hours' })
  expect(within(overview).getAllByText('No readings in the last 24 hours')).toHaveLength(3)
  expect(within(overview).getAllByText('—')).toHaveLength(3)
})

test('Overview handles a station without registered sensors', async () => {
  mockApi([], [], [])
  render(<App />)
  const overview = screen.getByRole('region', { name: 'Sensor summary for the last 24 hours' })
  await within(overview).findByText('No sensors registered', { selector: '.overview-picker-empty' })
  expect(within(overview).queryAllByRole('radio')).toHaveLength(0)
})

test('sensor colors stay fixed across all time ranges as sensors appear and readings reorder', async () => {
  const get = fetch
  const older = (reading: typeof readings[number], days: number) => ({
    ...reading, timestamp: reading.timestamp - days * 86_400_000,
  })
  const readingsByUrl = new Map([
    ['/api/collector/readings?period=day', [readings[1]]],
    ['/api/collector/readings?period=week', [older(readings[0], 2), readings[1]]],
    ['/api/collector/readings?period=month', [older(readings[1], 10), older(readings[0], 2), readings[1]]],
    ['/api/collector/readings?period=all', [older(readings[0], 40), older(readings[1], 10), older(readings[0], 2), readings[1]]],
  ])
  vi.stubGlobal('fetch', vi.fn((url: string, options?: RequestInit) => {
    const history = readingsByUrl.get(url)
    return history ? Promise.resolve({ ok: true, json: async () => history }) : get(url, options)
  }))
  const user = userEvent.setup()
  render(<App />)

  const legendItem = (name: string) => screen.findByRole('button', { name: `${name}, selected` })
  const colorOf = (item: HTMLElement) => item.style.getPropertyValue('--source-color')
  const balconyColor = colorOf(await legendItem('Balcony'))
  expect(balconyColor).not.toBe('')
  expect(screen.queryByRole('button', { name: 'Bathroom, selected' })).not.toBeInTheDocument()

  let bathroomColor: string | undefined
  for (const range of ['Week', 'Month', 'All time']) {
    await user.click(screen.getByRole('button', { name: range, exact: true }))
    const bathroom = await legendItem('Bathroom')
    bathroomColor ??= colorOf(bathroom)
    expect(bathroomColor).not.toBe(balconyColor)
    expect(colorOf(bathroom)).toBe(bathroomColor)
    expect(colorOf(await legendItem('Balcony'))).toBe(balconyColor)
    expect(Array.from(lines(), (line) => line.getAttribute('stroke'))).toEqual(
      expect.arrayContaining([balconyColor, bathroomColor]),
    )
  }

  await user.click(screen.getByRole('button', { name: 'Day', exact: true }))
  expect(colorOf(await legendItem('Balcony'))).toBe(balconyColor)
  expect(lines()).toHaveLength(1)
  expect(lines()[0]).toHaveAttribute('stroke', balconyColor)
})

test('both sensors are selected by default and both readings appear when a time is picked', async () => {
  const user = await loadDashboard()
  expect(lines()[0]).not.toHaveClass('dimmed')
  expect(lines()[1]).not.toHaveClass('dimmed')
  await pickReading(user)
  expect(selectedReadings()).toHaveLength(2)
  expect(selectedReadings()[0]).toHaveTextContent('Bathroom')
  expect(selectedReadings()[1]).toHaveTextContent('Balcony')
  expect(selectedReadings()[0]).toHaveTextContent('OK')
  expect(selectedReadings()[1]).toHaveTextContent('Low')
  expect(screen.queryByRole('button', { name: 'Battery' })).not.toBeInTheDocument()
})

test.each([
  ['Balcony', 'Bathroom', 1],
  ['Bathroom', 'Balcony', 0],
])('deselecting %s dims only its line and shows %s readings', async (deselected: string, selected: string, dimmedIndex: number) => {
  const user = await loadDashboard()
  await user.click(screen.getByRole('button', { name: `${deselected}, selected` }))
  expect(screen.getByRole('button', { name: `${deselected}, not selected` })).toHaveAttribute('aria-pressed', 'false')
  expect(screen.getByRole('button', { name: `${selected}, selected` })).toHaveAttribute('aria-pressed', 'true')
  expect(lines()[dimmedIndex]).toHaveClass('dimmed')
  expect(lines()[1 - dimmedIndex]).not.toHaveClass('dimmed')
  await pickReading(user)
  expect(selectedReadings()).toHaveLength(1)
  expect(within(selectedReadings()[0] as HTMLElement).getByText(selected)).toBeInTheDocument()
})

test('deselecting both dims both lines without selected readings', async () => {
  const user = await loadDashboard()
  await user.click(screen.getByRole('button', { name: 'Bathroom, selected' }))
  await user.click(screen.getByRole('button', { name: 'Balcony, selected' }))
  expect(screen.getByRole('button', { name: 'Bathroom, not selected' })).toHaveAttribute('aria-pressed', 'false')
  expect(screen.getByRole('button', { name: 'Balcony, not selected' })).toHaveAttribute('aria-pressed', 'false')
  expect(lines()[0]).toHaveClass('dimmed')
  expect(lines()[1]).toHaveClass('dimmed')
  await pickReading(user)
  expect(selectedReadings()).toHaveLength(0)
  expect(document.querySelectorAll('circle.selection-point')).toHaveLength(0)
  await user.click(screen.getByRole('button', { name: 'Balcony, not selected' }))
  expect(screen.getByRole('button', { name: 'Balcony, selected' })).toHaveAttribute('aria-pressed', 'true')
  expect(lines()[0]).toHaveClass('dimmed')
  expect(lines()[1]).not.toHaveClass('dimmed')
  expect(selectedReadings()).toHaveLength(1)
  expect(selectedReadings()[0]).toHaveTextContent('Balcony')
})
