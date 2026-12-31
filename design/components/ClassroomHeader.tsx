import { slot, type Mode } from "../slots.ts";
import { useLocale } from "../locale.tsx";

export interface ClassroomHeaderProps {
  mode: Mode;
  classroom_id: string;
  classroom_name: string;
  role_label: string;
  active: "stream" | "assignments" | "people" | "grades" | "similarity";
  subtitle?: string;
}

const TAB_LABELS = {
  en: {
    back: "All classrooms",
    stream: "Stream",
    assignments: "Assignments",
    people: "People",
    grades: "Grades",
    similarity: "Similarity",
  },
  th: {
    back: "ห้องเรียนทั้งหมด",
    stream: "ประกาศ",
    assignments: "งานที่มอบหมาย",
    people: "สมาชิก",
    grades: "คะแนน",
    similarity: "ความคล้าย",
  },
} as const;

const TAB_KEYS = ["stream", "assignments", "people", "grades", "similarity"] as const;

export function ClassroomHeader({
  mode,
  classroom_id,
  classroom_name,
  role_label,
  active,
  subtitle,
}: ClassroomHeaderProps) {
  const locale = useLocale();
  const labels = TAB_LABELS[locale];
  const base = `/classrooms/${classroom_id}/`;

  return (
    <div className="cls-header">
      <a href="/classrooms" className="task-back-link">
        ← {labels.back}
      </a>
      <div className="cls-title-row">
        <h1>{slot(mode, "classroom_name", classroom_name)}</h1>
        <span is-="badge" cap-="round" variant-="foreground0" className="cls-role-badge">
          {slot(mode, "role_label", role_label)}
        </span>
      </div>
      {subtitle !== undefined && subtitle !== "" && (
        <p className="m-0 text-muted">{slot(mode, "classroom_description", subtitle)}</p>
      )}
      <nav className="cls-tabs" aria-label="Classroom sections">
        {TAB_KEYS.map((key) => (
          <a
            key={key}
            href={base + key}
            aria-current={key === active ? "page" : undefined}
            className={key === active ? "cls-tab is-active" : "cls-tab"}
          >
            {labels[key]}
          </a>
        ))}
      </nav>
    </div>
  );
}
