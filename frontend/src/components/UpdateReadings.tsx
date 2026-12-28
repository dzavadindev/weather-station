import { useState } from 'react'
import { requestUpload, UploadRequestError } from '../api'

export function UpdateReadings({ onUpdated }: { onUpdated: () => void }) {
  const [updating, setUpdating] = useState(false)
  const [message, setMessage] = useState('')

  async function update() {
    if (updating) return
    setUpdating(true)
    setMessage('Checking the Pi…')
    try {
      const uploaded = await requestUpload()
      setMessage(uploaded === 0 ? 'No updates' : `Fetched ${uploaded} ${uploaded === 1 ? 'record' : 'records'}`)
      onUpdated()
    } catch (reason) {
      const status = reason instanceof UploadRequestError ? reason.status : null
      if (status === 409) {
        setMessage('An update is already running.')
      } else if (status === 503) {
        setMessage('Update is not configured.')
      } else if (status === 504) {
        setMessage('Update timed out. The Pi may still be uploading.')
      } else {
        setMessage('Could not update from the Pi. Try again.')
      }
    } finally {
      setUpdating(false)
    }
  }

  return (
    <div className="chart-update">
      <button type="button" disabled={updating} onClick={update}>Update</button>
      <span className="chart-update-status" role="status">{message}</span>
    </div>
  )
}
