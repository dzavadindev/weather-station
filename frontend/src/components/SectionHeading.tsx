import type { ReactNode } from 'react'

export function SectionHeading({ eyebrow, title, description, id, variant = 'section', action }: {
  eyebrow: string
  title: string
  description: string
  id?: string
  variant?: 'section' | 'selected'
  action?: ReactNode
}) {
  const heading = <h2 id={id}>{title}{variant === 'section' && <span className="heading-period">.</span>}</h2>

  return (
    <div className={variant === 'selected' ? 'selected-heading' : 'section-heading'}>
      <div>
        <p className="eyebrow">{eyebrow}</p>
        {action ? <div className="section-title">{heading}{action}</div> : heading}
      </div>
      {variant === 'selected' ? <span className="selected-caption">{description}</span> : <p>{description}</p>}
    </div>
  )
}
